#!/usr/bin/env sh
set -eu
umask 077

CERT_DIR="${CERT_DIR:-$(dirname "$0")/../certs}"
lan_ip="${LAN_IP-}"
if [ -n "$lan_ip" ]; then
    if ! awk -v ip="$lan_ip" 'BEGIN {
        if (split(ip, parts, ".") != 4) exit 1;
        for (i = 1; i <= 4; i++)
            if (parts[i] !~ /^[0-9]+$/ || length(parts[i]) > 3 || parts[i] + 0 > 255) exit 1;
    }'; then
        echo "LAN_IP must be an IPv4 address, for example 192.168.1.10" >&2
        exit 1
    fi
fi

verify_pair() {
    openssl x509 -checkend 86400 -noout -in "$CERT_DIR/$1.crt"
    cert_public=$(openssl x509 -in "$CERT_DIR/$1.crt" -pubkey -noout)
    key_public=$(openssl pkey -in "$CERT_DIR/$1.key" -pubout)
    if [ "$cert_public" != "$key_public" ]; then
        echo "Certificate and private key do not match: $1; files were not replaced" >&2
        return 1
    fi
}

mkdir -p "$CERT_DIR"
case "${1-}" in
    "")
        if [ -f "$CERT_DIR/ca.crt" ] && [ -f "$CERT_DIR/ca.key" ] &&
           [ -f "$CERT_DIR/server.crt" ] && [ -f "$CERT_DIR/server.key" ]; then
            verify_pair ca
            verify_pair server
            if ! openssl verify -x509_strict -purpose sslserver -CAfile "$CERT_DIR/ca.crt" \
                -verify_hostname core-tls "$CERT_DIR/server.crt"; then
                echo "Existing certificates fail strict TLS validation; files were not replaced." >&2
                echo "Generate a fresh set in a separate CERT_DIR and explicitly update client trust." >&2
                exit 1
            fi
            openssl verify -x509_strict -purpose sslserver -CAfile "$CERT_DIR/ca.crt" \
                -verify_hostname localhost "$CERT_DIR/server.crt"
            if [ -n "$lan_ip" ]; then
                openssl verify -x509_strict -purpose sslserver -CAfile "$CERT_DIR/ca.crt" \
                    -verify_ip "$lan_ip" "$CERT_DIR/server.crt"
            fi
            echo "Existing certificates verified; use --renew-server to add/change LAN_IP"
            exit 0
        fi
        for name in ca.crt ca.key server.crt server.key; do
            if [ -e "$CERT_DIR/$name" ]; then
                echo "Incomplete certificate set in $CERT_DIR; existing files were not replaced" >&2
                exit 1
            fi
        done
        openssl genrsa -out "$CERT_DIR/ca.key" 4096
        openssl req -x509 -new -key "$CERT_DIR/ca.key" -sha256 -days 3650 \
            -config "$(dirname "$0")/ca-cert.cnf" -out "$CERT_DIR/ca.crt"
        ;;
    --renew-server)
        if [ ! -f "$CERT_DIR/ca.key" ] || [ ! -f "$CERT_DIR/ca.crt" ]; then
            echo "The existing CA certificate and key are required" >&2
            exit 1
        fi
        verify_pair ca
        ;;
    *)
        echo "Usage: [CERT_DIR=...] [LAN_IP=192.168.1.10] $0 [--renew-server]" >&2
        exit 1
        ;;
esac

work_dir=$(mktemp -d "$CERT_DIR/server.XXXXXX")
cleanup() {
    rm -f "$work_dir/server.key" "$work_dir/server.crt" "$work_dir/server.csr" "$work_dir/ca.srl"
    rmdir "$work_dir"
}
trap cleanup EXIT
trap 'exit 1' HUP INT TERM

openssl genrsa -out "$work_dir/server.key" 2048
openssl req -new -key "$work_dir/server.key" -subj "/CN=core-tls" -out "$work_dir/server.csr"
san="DNS:core-tls,DNS:localhost,IP:127.0.0.1"
if [ -n "$lan_ip" ]; then
    san="$san,IP:$lan_ip"
fi
IOT_CERT_SUBJECT_ALT_NAME="$san" openssl x509 -req -in "$work_dir/server.csr" -CA "$CERT_DIR/ca.crt" \
    -CAkey "$CERT_DIR/ca.key" -CAserial "$work_dir/ca.srl" -CAcreateserial -out "$work_dir/server.crt" \
    -days 825 -sha256 -extfile "$(dirname "$0")/server-cert.cnf"
openssl verify -x509_strict -purpose sslserver -CAfile "$CERT_DIR/ca.crt" \
    -verify_hostname core-tls "$work_dir/server.crt"
chmod 644 "$work_dir/server.crt"
mv "$work_dir/server.key" "$CERT_DIR/server.key"
mv "$work_dir/server.crt" "$CERT_DIR/server.crt"
echo "Server certificate created in $CERT_DIR for core-tls and localhost"
if [ -n "$lan_ip" ]; then
    echo "Wi-Fi access: https://$lan_ip:8443/app/ (client must trust ca.crt)"
fi
