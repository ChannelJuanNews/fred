# make          build build/fred
# make test     build and run the tests against a throwaway copy
# make install  put the new build in bin/fred (then run: bin/fred install)
CXX      := clang++
CXXFLAGS := -std=c++20 -O2 -g -Wall -Wextra -Wshadow -MMD -MP -Isrc -isystem third_party $(EXTRA)
B        ?= build
CORE     := util when memory process engine fred mcp server
OBJECTS  := $(CORE:%=$(B)/%.o)

$(B)/fred: $(B)/main.o $(OBJECTS)
	$(CXX) $(CXXFLAGS) -o $@ $^

# Needs nothing from Fred, so it only changes, and only loses its macOS permission, when its own source does.
$(B)/fred-texts: src/texts.cpp | $(B)
	$(CXX) -std=c++20 -O2 -Wall -Wextra -isystem third_party $(EXTRA) -o $@ $< -lsqlite3

$(B)/test_fred: $(B)/test_fred.o $(B)/util.o $(B)/when.o $(B)/process.o $(B)/engine.o
	$(CXX) $(CXXFLAGS) -o $@ $^ -lsqlite3

$(B)/fake_claude: $(B)/fake_claude.o
	$(CXX) $(CXXFLAGS) -o $@ $^

$(B)/%.o: src/%.cpp | $(B)
	$(CXX) $(CXXFLAGS) -c -o $@ $<

$(B)/%.o: tests/%.cpp | $(B)
	$(CXX) $(CXXFLAGS) -c -o $@ $<

$(B):
	mkdir -p $(B)

test: $(B)/fred $(B)/fred-texts $(B)/test_fred $(B)/fake_claude
	$(B)/test_fred

# Replace the file rather than writing into it, so a running Fred is not disturbed.
install: $(B)/fred $(B)/fred-texts
	mkdir -p bin
	cp $(B)/fred bin/fred.new
	mv -f bin/fred.new bin/fred
	cmp -s $(B)/fred-texts bin/fred-texts || { cp $(B)/fred-texts bin/fred-texts.new && mv -f bin/fred-texts.new bin/fred-texts; }

clean:
	rm -rf $(B)

.PHONY: test install clean
-include $(wildcard $(B)/*.d)
