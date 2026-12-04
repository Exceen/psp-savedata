# Tests

End-to-end tests for the sync decisions: real server (`server/app.py`), real macOS client
(`macos/savedata-sync`) and the real PSP client code built for the Mac (`build/psp-host`).

The PSP SDK is replaced by stand-ins in `stub/`: `ms0:/` is a test folder, the screen is captured
as text, buttons are answered by the test runner, WiFi always connects. `PSP_CLOCK_OFFSET` /
`PSP_TZ_UTC` simulate a wrong PSP clock.

    /opt/homebrew/bin/python3.13 -m venv .venv && .venv/bin/pip install -r ../server/requirements.txt
    (cd ../macos && make)
    ./build.sh
    .venv/bin/python run_tests.py            # all scenarios
    .venv/bin/python run_tests.py files_     # only names containing "files_"

`REPO`, `PSP_SRC`, `BUILD_DIR` and `PSP_HOST` point the tests at another checkout / build.
