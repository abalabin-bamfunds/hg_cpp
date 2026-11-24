# WSS CA bundles

WSS retains Beast and uses OpenSSL certificate-chain and hostname verification.
It no longer depends on Certify, whose repository is archived and whose author
[reported limitations](https://github.com/djarek/certify/issues/58#issuecomment-589948804)
integrating asynchronous native verification with OpenSSL.

Python WSS clients use `SSL_CERT_FILE` when set, otherwise certifi's maintained CA
bundle so relocatable wheels do not depend on build-machine CA paths. C++ clients
use configured OpenSSL CA paths and the existing Linux runtime path discovery.
An explicit `ca_file` replaces default trust in both APIs. Native Windows and
macOS trust-store integration is
outside this implementation.

HTTPS retains libcurl's trust handling. See
[Client TLS trust](../../user/extensions/web.md#client-tls-trust) for configuration.
