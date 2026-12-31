The Pulse gateway and WebAssembly graphics module use C11.
Run python3 build.py, then python3 tests/integration.py, python3 tests/providers.py and python3 tests/http_regression.py.
Use the isolated pulse_identity_fixture target for OAuth tests. Never enable test endpoints in a production binary.
