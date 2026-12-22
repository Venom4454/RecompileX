# TechnicalDebt

## add Local Mac mini process lifecycle

- [Local Mac mini build orchestration](../../tools/ios/probe/local_build.py) (Build) - Darwin's real worker-to-grandchild lock inheritance, Homebrew/Xcode environment, Termius disconnect behavior, and baseline migration have not been exercised on the user's Mac mini. Linux subprocess tests cover lock inheritance and handoff only. Closes when: the user runs the portable process-tree tests and launcher `doctor`, `verify` and baseline migration on the Mac mini. Labels: macos, tested
