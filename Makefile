# make          build build/fred
# make test     build and run the tests against a throwaway copy
# make release  publish the version in VERSION to every installed Fred (owner only)
# make install  put the new build in bin/ (then run: bin/fred install)
CXX      := clang++
CXXFLAGS := -std=c++20 -O2 -g -Wall -Wextra -Wshadow -MMD -MP -Isrc -isystem third_party -isystem third_party/monocypher $(EXTRA)
B        ?= build
CORE     := util when memory process engine forget mac net update fred mcp server
OBJECTS  := $(CORE:%=$(B)/%.o) $(B)/monocypher.o

$(B)/fred: $(B)/main.o $(OBJECTS)
	$(CXX) $(CXXFLAGS) -o $@ $^

# Needs nothing from Fred, so it only changes, and only loses its macOS permission, when its own source does.
$(B)/fred-texts: src/texts.cpp | $(B)
	$(CXX) -std=c++20 -O2 -Wall -Wextra -isystem third_party $(EXTRA) -o $@ $< -lsqlite3

# The window. Like fred-texts, rebuilt only when its own source changes, because macOS then asks about the microphone again.
APP := $(B)/Fred.app
$(APP)/Contents/MacOS/Fred: app/Fred.mm app/Info.plist app/Fred.icns | $(B)
	mkdir -p $(APP)/Contents/MacOS $(APP)/Contents/Resources
	cp app/Info.plist $(APP)/Contents/
	cp app/Fred.icns $(APP)/Contents/Resources/
	$(CXX) -std=c++20 -O2 -Wall -Wextra -fobjc-arc $(EXTRA) -o $@ $< -framework Cocoa -framework WebKit -framework Speech -framework AVFoundation
	tools/codesign.sh com.fred.window $(APP)

$(B)/test_fred: $(B)/test_fred.o $(B)/monocypher.o $(B)/util.o $(B)/update.o $(B)/when.o $(B)/process.o $(B)/engine.o
	$(CXX) $(CXXFLAGS) -o $@ $^ -lsqlite3

$(B)/fake_claude: $(B)/fake_claude.o
	$(CXX) $(CXXFLAGS) -o $@ $^

$(B)/monocypher.o: third_party/monocypher/monocypher.c | $(B)
	clang -std=c99 -O2 $(EXTRA) -c -o $@ $<

$(B)/%.o: src/%.cpp | $(B)
	$(CXX) $(CXXFLAGS) -c -o $@ $<

$(B)/%.o: tests/%.cpp | $(B)
	$(CXX) $(CXXFLAGS) -c -o $@ $<

$(B):
	mkdir -p $(B)

test: $(B)/fred $(B)/fred-texts $(APP)/Contents/MacOS/Fred $(B)/test_fred $(B)/fake_claude
	$(B)/test_fred

# Replace the file rather than writing into it, so a running Fred is not disturbed.
install: $(B)/fred $(B)/fred-texts $(APP)/Contents/MacOS/Fred
	mkdir -p bin
	cp $(B)/fred bin/fred.new
	tools/codesign.sh com.fred.agent bin/fred.new
	mv -f bin/fred.new bin/fred
	cmp -s $(B)/fred-texts bin/fred-texts || { cp $(B)/fred-texts bin/fred-texts.new && mv -f bin/fred-texts.new bin/fred-texts; }
	diff -rq $(APP) bin/Fred.app >/dev/null 2>&1 || { rm -rf bin/Fred.app && ditto $(APP) bin/Fred.app; }

release:
	tools/release.sh

clean:
	rm -rf $(B)

.PHONY: test install release clean
-include $(wildcard $(B)/*.d)
