#!/usr/bin/env sh
# Create a private authority and a broker certificate for TLS on the LAN.
#
#   deploy/tls/make-certs.sh IP:192.168.1.10 DNS:broker.lan
#
# List every address or name that clients use to reach the broker. Writes into certs/
# (gitignored): broker_ca.pem (provision to the panel and give to the gateway), server.crt,
# server.key and stack.env (the two Portainer variables). Run again to renew the server
# certificate; the authority is kept, so clients need no change.
set -eu
[ "$#" -gt 0 ] || { echo "usage: $0 IP:<address>|DNS:<name> ..." >&2; exit 2; }
for name in "$@"; do
    case "$name" in IP:?*|DNS:?*) ;; *) echo "expected IP:... or DNS:..., got $name" >&2; exit 2 ;; esac
done
out=$(cd "$(dirname "$0")/../.." && pwd)/certs
umask 077
mkdir -p "$out"
cd "$out"
if [ ! -f broker_ca.key ]; then
    openssl req -x509 -newkey ec -pkeyopt ec_paramgen_curve:prime256v1 -nodes -days 3650 \
        -subj "/CN=Smart Screen CA" -keyout broker_ca.key -out broker_ca.pem \
        -addext "basicConstraints=critical,CA:TRUE" -addext "keyUsage=critical,keyCertSign,cRLSign"
fi
san=$(IFS=,; echo "$*")
openssl req -newkey ec -pkeyopt ec_paramgen_curve:prime256v1 -nodes -subj "/CN=smart-screen-broker" \
    -keyout server.key -out server.csr
printf 'subjectAltName=%s\nextendedKeyUsage=serverAuth\nauthorityKeyIdentifier=keyid\n' "$san" > server.ext
openssl x509 -req -in server.csr -CA broker_ca.pem -CAkey broker_ca.key -CAcreateserial \
    -days 825 -extfile server.ext -out server.crt
printf 'MQTT_TLS_CERT_B64=%s\nMQTT_TLS_KEY_B64=%s\n' \
    "$(base64 < server.crt | tr -d '\n')" "$(base64 < server.key | tr -d '\n')" > stack.env
chmod 644 broker_ca.pem
echo "Wrote $out: broker_ca.pem, server.crt, server.key, stack.env (keep broker_ca.key private)"
