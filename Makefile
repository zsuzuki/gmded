CXX ?= clang++
BREW_PREFIX ?= $(if $(wildcard /opt/homebrew/include/md4c.h),/opt/homebrew,/usr/local)
CPPFLAGS += -Isrc -isystem $(BREW_PREFIX)/include
CXXFLAGS ?= -O3 -DNDEBUG
CXXFLAGS += -std=c++20 -Wall -Wextra -Wpedantic -MMD -MP
LDFLAGS += -L$(BREW_PREFIX)/lib
LDLIBS += -lmd4c -lmd4c-html -lunistring -ljson-c -lcurl -framework CoreFoundation \
          -framework Foundation -framework NaturalLanguage -framework CoreServices
PREFIX ?= $(HOME)/.local
CORE = build/text.o build/document.o build/file.o build/markdown.o build/insert.o build/blocks.o \
       build/view.o build/editor.o build/lists.o build/dictionary.o build/export.o build/export_mac.o \
       build/terminal.o build/mouse.o build/http.o build/lookup.o build/omlx.o build/question.o build/question_view.o build/ai_edit.o

.PHONY: all test test-omlx test-export test-dictionary bench clean install
all: gmded
gmded: $(CORE) build/main.o
	$(CXX) $(LDFLAGS) $^ $(LDLIBS) -o $@
build/%.o: src/%.cpp | build
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) -c $< -o $@
build/%.o: src/%.mm | build
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) -fobjc-arc -c $< -o $@
build:
	mkdir -p $@
build/check: tests/check.cpp $(CORE) | build
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) -UNDEBUG $(LDFLAGS) $< $(CORE) $(LDLIBS) -o $@
test: gmded build/check
	./build/check
	python3 -B tests/pty_test.py ./gmded
test-omlx: gmded
	python3 -B tests/omlx_test.py ./gmded
test-export: gmded
	GMDED_TEST_CHROME=1 python3 -B tests/pty_test.py ./gmded -k test_chrome
test-dictionary: gmded
	GMDED_TEST_DICTIONARY=1 python3 -B tests/pty_test.py ./gmded -k test_dictionary
bench: build/check
	./build/check --bench
install: gmded
	install -d "$(DESTDIR)$(PREFIX)/bin"
	install -m 755 gmded "$(DESTDIR)$(PREFIX)/bin/gmded"
clean:
	$(RM) -r build gmded
-include build/*.d
