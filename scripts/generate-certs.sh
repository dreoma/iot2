#!/usr/bin/env sh
set -eu
umask 077

CERT_DIR="${CERT_DIR:-$(dirname "$0")/../certs}"
mkdir -p "$CERT_DIR"

if [ -f "$CERT_DIR/ca.crt" ] && [ -f "$CERT_DIR/ca.key" ] &&
   [ -f "$CERT_DIR/server.crt" ] && [ -f "$CERT_DIR/server.key" ]; then
    openssl verify -CAfile "$CERT_DIR/ca.crt" -verify_hostname core-tls "$CERT_DIR/server.crt"
    openssl x509 -checkend 86400 -noout -in "$CERT_DIR/ca.crt"
    openssl x509 -checkend 86400 -noout -in "$CERT_DIR/server.crt"
    for name in ca server; do
        cert_public=$(openssl x509 -in "$CERT_DIR/$name.crt" -pubkey -noout)
        key_public=$(openssl pkey -in "$CERT_DIR/$name.key" -pubout)
        if [ "$cert_public" != "$key_public" ]; then
            echo "Certificate and private key do not match: $name; files were not replaced" >&2
            exit 1
        fi
    done
    echo "Existing certificates verified in $CERT_DIR"
    exit 0
fi
for name in ca.crt ca.key server.crt server.key; do
    if [ -e "$CERT_DIR/$name" ]; then
        echo "Incomplete certificate set in $CERT_DIR; existing files were not replaced" >&2
        exit 1
    fi
done

# Local CA and a server certificate valid for the Docker service core-tls.
openssl genrsa -out "$CERT_DIR/ca.key" 4096
openssl req -x509 -new -key "$CERT_DIR/ca.key" -sha256 -days 3650 \
    -subj "/CN=iot-local-ca" -out "$CERT_DIR/ca.crt"
openssl genrsa -out "$CERT_DIR/server.key" 2048
openssl req -new -key "$CERT_DIR/server.key" -subj "/CN=core-tls" \
    -out "$CERT_DIR/server.csr"
openssl x509 -req -in "$CERT_DIR/server.csr" -CA "$CERT_DIR/ca.crt" \
    -CAkey "$CERT_DIR/ca.key" -CAserial "$CERT_DIR/ca.srl" -CAcreateserial -out "$CERT_DIR/server.crt" \
    -days 825 -sha256 -extfile "$(dirname "$0")/server-cert.cnf"
rm "$CERT_DIR/server.csr" "$CERT_DIR/ca.srl"
openssl verify -CAfile "$CERT_DIR/ca.crt" -verify_hostname core-tls "$CERT_DIR/server.crt"
echo "Certificates created in $CERT_DIR"
