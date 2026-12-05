# TLS and Nginx regression checks

The supported deployment terminates HTTPS in Nginx and uses HTTP on the private
network between Nginx and Core. TLS verification remains enabled in the adapter
and API clients. Do not solve certificate errors with `-k` or disabled peer checks.

## Native observations

On the Linux/WSL stand using locally built Drogon 1.9.11:

- 20 directly terminated Drogon HTTPS `/health` calls returned 200 with successful
  CA/hostname validation. Two `ENOTCONN / sockets::shutdownWrite` diagnostics appeared
  while closing these connections; the process stayed alive.
- Trantor's `Logger(SourceFile,int,bool)` assigns the FATAL label to system-error
  messages. The label alone is not evidence that the process terminated.
- The same 20 calls through Nginx → HTTP Core returned 200 with successful TLS
  validation and no Core socket-close diagnostics.
- 57 API tests passed through Nginx, including actual Telegram-mock/Mailpit
  delivery and request-size limits. This is native verification, not Docker proof.

No third-party source was patched and no log filter was added. Direct Drogon TLS
still has the observed upstream close diagnostic; it is not the deployment's TLS
termination path. A future upgrade of Drogon/Trantor should repeat both checks.

## Certificate correction

The old generated root lacked the CA keyUsage extension. Strict OpenSSL
verification rejected it despite ordinary curl verification succeeding.
[ca-cert.cnf](../scripts/ca-cert.cnf) now explicitly sets critical CA constraints,
keyCertSign/cRLSign, SKI and AKI. The server certificate has SAN, serverAuth,
keyUsage and CA:FALSE. Issuance/reuse validates with `openssl verify -x509_strict`.

Existing roots are never overwritten silently. If validation rejects an old root,
generate a replacement in a separate directory, back up the old set, update client
trust explicitly and only then switch the mounted certificates. Renewing a server
certificate alone cannot add missing extensions to its CA.

## Automated DNS/TLS test

```sh
CERT_DIR=build/nginx-certs sh scripts/generate-certs.sh
cmake -S tests -B build/local-tests
cmake --build build/local-tests --target nginx_dns_test
build/local-tests/nginx_dns_test --nginx nginx \
  --ca build/nginx-certs/ca.crt --cert build/nginx-certs/server.crt \
  --key build/nginx-certs/server.key
```

The test requires Nginx, OpenSSL, CMake, C++20, libcurl, nlohmann_json, and Drogon,
with permission to bind temporary loopback ports. Both production and test Nginx server configurations
are read from the repository. Only fixture addresses, certificates and ports are
substituted; a local DNS server changes the backend A record from 127.0.0.1 to
127.0.0.2. The same Nginx master must pick up the change, preserve the request URI
and pass strict CA/hostname validation. Servers/processes/temp files are cleaned up.

The fixture uses a one-second DNS cache for speed. Deployment uses Docker's
127.0.0.11 resolver with a ten-second cache; the Docker resolver itself still needs
verification on an actual Docker host. GitLab CI includes this native regression
job, but the remote pipeline has not been run here.
