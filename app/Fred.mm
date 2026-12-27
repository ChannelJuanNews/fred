// Fred's window. It shows the page Fred serves on this Mac and gives it ears: macOS does the listening.
// Fred himself is a separate background program, so closing the window does not stop him.
#import <AVFoundation/AVFoundation.h>
#import <Cocoa/Cocoa.h>
#import <Speech/Speech.h>
#import <WebKit/WebKit.h>

#include <unistd.h>

// Stands in for the browser's speech recognition, which a plain window does not have.
static NSString* const EARS = @R"(
window.inApp = true;
window.SpeechRecognition = class {
  start() { window.nativeEar = this; this.id = window.nativeEarId = (window.nativeEarId || 0) + 1; webkit.messageHandlers.fred.postMessage({ do: 'listen', id: this.id, lang: this.lang || '' }); }
  abort() { webkit.messageHandlers.fred.postMessage({ do: 'stop', id: this.id }); }
};
window.heardBy = (id, kind, text) => {
  const ear = window.nativeEar;
  if (!ear || ear.id !== id) return;
  if (kind === 'words') ear.onresult?.({ results: [[{ transcript: text }]] });
  else if (kind === 'error') ear.onerror?.({ error: text });
  else { window.nativeEar = null; ear.onend?.(); }
};
)";

@interface Ear : NSObject
@property(copy) void (^tell)(NSInteger ear, NSString* kind, NSString* text);
- (void)listen:(NSInteger)ear language:(NSString*)language;
- (void)stop:(NSInteger)ear;
@end

@implementation Ear {
    AVAudioEngine* engine_;
    SFSpeechRecognizer* recognizer_;
    SFSpeechAudioBufferRecognitionRequest* request_;
    SFSpeechRecognitionTask* task_;
    NSTimer* silence_;
    NSInteger ear_; // the one being served, or 0
}

- (void)listen:(NSInteger)ear language:(NSString*)language {
    [self stop:ear_];
    ear_ = ear;
    if (![AVCaptureDevice defaultDeviceWithMediaType:AVMediaTypeAudio]) return [self fail:@"audio-capture"]; // such as a Mac mini
    [SFSpeechRecognizer requestAuthorization:^(SFSpeechRecognizerAuthorizationStatus status) {
        [AVCaptureDevice requestAccessForMediaType:AVMediaTypeAudio completionHandler:^(BOOL microphone) {
            dispatch_async(dispatch_get_main_queue(), ^{
                if (self->ear_ != ear) return; // stopped while macOS was asking
                if (status != SFSpeechRecognizerAuthorizationStatusAuthorized || !microphone) return [self fail:@"not-allowed"];
                [self begin:language];
            });
        }];
    }];
}

- (void)begin:(NSString*)language {
    NSInteger ear = ear_;
    recognizer_ = [[SFSpeechRecognizer alloc] initWithLocale:[NSLocale localeWithLocaleIdentifier:language.length ? language : NSLocale.currentLocale.localeIdentifier]];
    if (!recognizer_) recognizer_ = [[SFSpeechRecognizer alloc] init];
    if (!recognizer_.available) return [self fail:@"network"];
    request_ = [[SFSpeechAudioBufferRecognitionRequest alloc] init];
    request_.shouldReportPartialResults = YES;
    request_.addsPunctuation = YES;
    request_.requiresOnDeviceRecognition = recognizer_.supportsOnDeviceRecognition; // keep the owner's voice on this Mac when it can be
    engine_ = [[AVAudioEngine alloc] init];
    AVAudioFormat* format = [engine_.inputNode outputFormatForBus:0];
    if (format.channelCount == 0 || format.sampleRate == 0) return [self fail:@"audio-capture"];
    SFSpeechAudioBufferRecognitionRequest* request = request_;
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations" // its replacement needs macOS 27
    [engine_.inputNode installTapOnBus:0 bufferSize:1024 format:format block:^(AVAudioPCMBuffer* buffer, AVAudioTime*) { [request appendAudioPCMBuffer:buffer]; }];
#pragma clang diagnostic pop
    NSError* error = nil;
    if (![engine_ startAndReturnError:&error]) return [self fail:@"audio-capture"];
    [self endAfter:8];
    task_ = [recognizer_ recognitionTaskWithRequest:request_ resultHandler:^(SFSpeechRecognitionResult* result, NSError* trouble) {
        dispatch_async(dispatch_get_main_queue(), ^{
            if (self->ear_ != ear) return;
            NSString* words = result.bestTranscription.formattedString;
            if (words.length) {
                self.tell(ear, @"words", words);
                [self endAfter:1.4]; // a pause this long means they have finished
            }
            if (result.isFinal || trouble) [self stop:ear];
        });
    }];
}

- (void)endAfter:(NSTimeInterval)seconds {
    NSInteger ear = ear_;
    [silence_ invalidate];
    silence_ = [NSTimer scheduledTimerWithTimeInterval:seconds repeats:NO block:^(NSTimer*) { [self stop:ear]; }];
}

- (void)fail:(NSString*)why {
    self.tell(ear_, @"error", why);
    [self stop:ear_];
}

- (void)stop:(NSInteger)ear {
    if (!ear || ear != ear_) return;
    ear_ = 0;
    [silence_ invalidate];
    if (engine_) {
        [engine_.inputNode removeTapOnBus:0];
        [engine_ stop];
    }
    [request_ endAudio];
    [task_ cancel];
    engine_ = nil, request_ = nil, task_ = nil, recognizer_ = nil;
    self.tell(ear, @"end", @"");
}
@end

@interface App : NSObject <NSApplicationDelegate, WKNavigationDelegate, WKUIDelegate, WKScriptMessageHandler>
@end

@implementation App {
    NSWindow* window_;
    WKWebView* page_;
    Ear* ear_;
    NSURL* home_;
    BOOL woken_;
}

- (void)applicationDidFinishLaunching:(NSNotification*)note {
    NSInteger port = [NSUserDefaults.standardUserDefaults integerForKey:@"port"]; // set by `fred install`
    home_ = [NSURL URLWithString:[NSString stringWithFormat:@"http://localhost:%ld/", port ? port : 4747L]];

    WKWebViewConfiguration* setup = [[WKWebViewConfiguration alloc] init];
    setup.mediaTypesRequiringUserActionForPlayback = WKAudiovisualMediaTypeNone;
    [setup.userContentController addScriptMessageHandler:self name:@"fred"];
    [setup.userContentController addUserScript:[[WKUserScript alloc] initWithSource:EARS injectionTime:WKUserScriptInjectionTimeAtDocumentStart forMainFrameOnly:YES]];
    page_ = [[WKWebView alloc] initWithFrame:NSMakeRect(0, 0, 1180, 820) configuration:setup];
    page_.navigationDelegate = self;
    page_.UIDelegate = self;

    ear_ = [[Ear alloc] init];
    __weak WKWebView* page = page_;
    ear_.tell = ^(NSInteger ear, NSString* kind, NSString* text) {
        [page callAsyncJavaScript:@"heardBy(ear, kind, text)" arguments:@{@"ear": @(ear), @"kind": kind, @"text": text} inFrame:nil inContentWorld:WKContentWorld.pageWorld completionHandler:nil];
    };

    window_ = [[NSWindow alloc] initWithContentRect:page_.frame
                                          styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable | NSWindowStyleMaskMiniaturizable | NSWindowStyleMaskResizable
                                            backing:NSBackingStoreBuffered defer:NO];
    window_.title = @"Fred";
    window_.titleVisibility = NSWindowTitleHidden;
    window_.titlebarAppearsTransparent = YES;
    window_.appearance = [NSAppearance appearanceNamed:NSAppearanceNameDarkAqua];
    window_.backgroundColor = [NSColor colorWithSRGBRed:.039 green:.063 blue:.086 alpha:1];
    window_.releasedWhenClosed = NO;
    window_.contentMinSize = NSMakeSize(420, 520);
    window_.contentView = page_;
    [window_ center];
    window_.frameAutosaveName = @"Fred";
    [window_ makeKeyAndOrderFront:nil];
    [NSApp activateIgnoringOtherApps:YES];
    [self open];
}

- (void)open {
    [page_ loadRequest:[NSURLRequest requestWithURL:home_ cachePolicy:NSURLRequestReloadIgnoringLocalCacheData timeoutInterval:5]];
}

- (void)reload:(id)sender { [self open]; }

// Fred is not answering: start him if he is installed, say so, and keep trying.
- (void)webView:(WKWebView*)view didFailProvisionalNavigation:(WKNavigation*)navigation withError:(NSError*)error {
    if (error.code == NSURLErrorCancelled) return;
    if (!woken_) {
        woken_ = YES;
        NSString* domain = [NSString stringWithFormat:@"gui/%d", getuid()];
        NSString* plist = [@"~/Library/LaunchAgents/com.fred.agent.plist" stringByExpandingTildeInPath];
        for (NSArray* arguments in @[@[@"bootstrap", domain, plist], @[@"kickstart", [domain stringByAppendingString:@"/com.fred.agent"]]]) {
            NSTask* task = [[NSTask alloc] init];
            task.executableURL = [NSURL fileURLWithPath:@"/bin/launchctl"];
            task.arguments = arguments;
            task.standardError = NSFileHandle.fileHandleWithNullDevice;
            if ([task launchAndReturnError:nil]) [task waitUntilExit];
        }
        [page_ loadHTMLString:@"<meta name=color-scheme content='light dark'><body style='font:17px Avenir Next;display:grid;place-items:center;height:90vh;text-align:center'>"
                              @"<p><b>Waking Fred up</b><br>If macOS asks whether fred may use a folder, click Allow.<br>If this stays, run fred install in Terminal.</p>" baseURL:nil];
    }
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, NSEC_PER_SEC), dispatch_get_main_queue(), ^{ [self open]; });
}

- (void)webViewWebContentProcessDidTerminate:(WKWebView*)view { [self open]; }

// Only Fred's own page belongs in this window. Anything else opens in the browser.
- (BOOL)ours:(NSURL*)url { return [url.scheme isEqual:home_.scheme] && [url.host isEqual:home_.host] && [url.port isEqual:home_.port]; }

- (void)webView:(WKWebView*)view decidePolicyForNavigationAction:(WKNavigationAction*)action decisionHandler:(void (^)(WKNavigationActionPolicy))decide {
    NSURL* url = action.request.URL;
    if ([self ours:url] || [url.absoluteString isEqual:@"about:blank"]) return decide(WKNavigationActionPolicyAllow);
    decide(WKNavigationActionPolicyCancel);
    if (action.navigationType == WKNavigationTypeLinkActivated && ([url.scheme isEqual:@"https"] || [url.scheme isEqual:@"http"])) [NSWorkspace.sharedWorkspace openURL:url];
}

- (void)webView:(WKWebView*)view runJavaScriptConfirmPanelWithMessage:(NSString*)message initiatedByFrame:(WKFrameInfo*)frame completionHandler:(void (^)(BOOL))answer {
    NSAlert* alert = [[NSAlert alloc] init];
    alert.messageText = message;
    [alert addButtonWithTitle:@"OK"];
    [alert addButtonWithTitle:@"Cancel"];
    [alert beginSheetModalForWindow:window_ completionHandler:^(NSModalResponse response) { answer(response == NSAlertFirstButtonReturn); }];
}

- (void)userContentController:(WKUserContentController*)controller didReceiveScriptMessage:(WKScriptMessage*)message {
    if (!message.frameInfo.mainFrame || ![self ours:message.frameInfo.request.URL] || ![message.body isKindOfClass:NSDictionary.class]) return;
    NSDictionary* body = message.body;
    if (![body[@"id"] isKindOfClass:NSNumber.class]) return;
    if ([body[@"do"] isEqual:@"listen"]) [ear_ listen:[body[@"id"] integerValue] language:[body[@"lang"] isKindOfClass:NSString.class] ? body[@"lang"] : @""];
    if ([body[@"do"] isEqual:@"stop"]) [ear_ stop:[body[@"id"] integerValue]];
}

- (BOOL)applicationShouldTerminateAfterLastWindowClosed:(NSApplication*)app { return YES; }
@end

static NSMenu* menu(NSMenu* bar, NSString* title) {
    NSMenuItem* item = [bar addItemWithTitle:title action:nil keyEquivalent:@""];
    item.submenu = [[NSMenu alloc] initWithTitle:title];
    return item.submenu;
}

int main() {
    @autoreleasepool {
        NSApplication* app = NSApplication.sharedApplication;
        app.activationPolicy = NSApplicationActivationPolicyRegular;
        App* fred = [[App alloc] init];
        app.delegate = fred;

        NSMenu* bar = [[NSMenu alloc] init];
        NSMenu* own = menu(bar, @"Fred");
        [own addItemWithTitle:@"About Fred" action:@selector(orderFrontStandardAboutPanel:) keyEquivalent:@""];
        [own addItem:NSMenuItem.separatorItem];
        [own addItemWithTitle:@"Hide Fred" action:@selector(hide:) keyEquivalent:@"h"];
        [own addItemWithTitle:@"Close Window (Fred Keeps Working)" action:@selector(terminate:) keyEquivalent:@"q"];
        NSMenu* edit = menu(bar, @"Edit"); // without this, copy and paste do not work
        [edit addItemWithTitle:@"Undo" action:@selector(undo:) keyEquivalent:@"z"];
        [edit addItemWithTitle:@"Redo" action:@selector(redo:) keyEquivalent:@"Z"];
        [edit addItem:NSMenuItem.separatorItem];
        [edit addItemWithTitle:@"Cut" action:@selector(cut:) keyEquivalent:@"x"];
        [edit addItemWithTitle:@"Copy" action:@selector(copy:) keyEquivalent:@"c"];
        [edit addItemWithTitle:@"Paste" action:@selector(paste:) keyEquivalent:@"v"];
        [edit addItemWithTitle:@"Select All" action:@selector(selectAll:) keyEquivalent:@"a"];
        NSMenu* view = menu(bar, @"Window");
        [view addItemWithTitle:@"Reload" action:@selector(reload:) keyEquivalent:@"r"];
        [view addItemWithTitle:@"Minimize" action:@selector(performMiniaturize:) keyEquivalent:@"m"];
        [view addItemWithTitle:@"Close" action:@selector(performClose:) keyEquivalent:@"w"];
        app.mainMenu = bar;
#ifdef FRED_CHECK
#include "check.inc"
#endif
        [app run];
    }
}
