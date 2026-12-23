# iPF760 Free Layout app and its login agent.
#   make            build build/iPF760 Free Layout.app (universal, ad-hoc signed)
#   make install    copy to /Applications and load the agent for this user (no sudo)
#   make uninstall

APP     = build/iPF760 Free Layout.app
SWIFTC  = swiftc -O -swift-version 5
SHARED  = Sources/Shared/Spool.swift
APPSRC  = $(wildcard Sources/App/*.swift)
AGENT   = com.ipf760driver.ipf760.freelayout.agent
PLIST   = $(HOME)/Library/LaunchAgents/$(AGENT).plist

all: $(APP)

build/arm64/app build/x86_64/app: $(APPSRC) $(SHARED)
build/%/app:
	@mkdir -p build/$*
	$(SWIFTC) -target $*-apple-macos14.0 -parse-as-library -o $@ $(APPSRC) $(SHARED)

build/%/agent: Sources/Agent/main.swift $(SHARED)
	@mkdir -p build/$*
	$(SWIFTC) -target $*-apple-macos14.0 -o $@ Sources/Agent/main.swift $(SHARED)

$(APP): build/arm64/app build/x86_64/app build/arm64/agent build/x86_64/agent Resources/Info.plist
	@mkdir -p "$(APP)/Contents/MacOS"
	cp Resources/Info.plist "$(APP)/Contents/Info.plist"
	lipo -create build/arm64/app build/x86_64/app -output "$(APP)/Contents/MacOS/iPF760FreeLayout"
	lipo -create build/arm64/agent build/x86_64/agent -output "$(APP)/Contents/MacOS/FreeLayoutAgent"
	codesign --force --deep --sign - "$(APP)"

install: $(APP)
	rm -rf "/Applications/iPF760 Free Layout.app"
	cp -R "$(APP)" /Applications/
	mkdir -p $(HOME)/Library/LaunchAgents
	cp Resources/$(AGENT).plist $(PLIST)
	-launchctl bootout gui/$$(id -u) $(PLIST) 2>/dev/null
	launchctl bootstrap gui/$$(id -u) $(PLIST)

uninstall:
	-launchctl bootout gui/$$(id -u) $(PLIST)
	rm -f $(PLIST)
	rm -rf "/Applications/iPF760 Free Layout.app"

clean:
	rm -rf build

.PHONY: all install uninstall clean
