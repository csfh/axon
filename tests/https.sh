#!/bin/sh
# std/http over https, against the test server of OpenSSL with certificates made here.

set -u

BIN="${1:-./build/debug/axon}"
failures=0
passed=0

if ! command -v openssl >/dev/null 2>&1; then
    echo "skipped: there is no openssl"
    exit 0
fi

tmp_dir=$(mktemp -d)
servers=
trap 'for pid in $servers; do kill "$pid" 2>/dev/null; done; rm -rf "$tmp_dir"' EXIT
export AXON_CACHE_DIR="$tmp_dir/cache"
mkdir "$tmp_dir/www"

# check NAME WANT: compares with $got
check() {
    if [ "$got" = "$2" ]; then
        printf '  ok   %s\n' "$1"
        passed=$((passed + 1))
    else
        printf 'FAIL %s: got "%s", want "%s"\n' "$1" "$got" "$2" >&2
        failures=$((failures + 1))
    fi
}

# certificate NAME DAYS SUBJECT_ALT_NAME
certificate() {
    openssl req -new -newkey ec -pkeyopt ec_paramgen_curve:P-256 -nodes -subj "/CN=$1" \
        -keyout "$tmp_dir/$1.key" -out "$tmp_dir/$1.csr" 2>/dev/null
    echo "subjectAltName=$3" >"$tmp_dir/$1.ext"
    openssl x509 -req -in "$tmp_dir/$1.csr" -CA "$tmp_dir/ca.pem" -CAkey "$tmp_dir/ca.key" \
        -not_before 20200101000000Z -not_after "$2" -extfile "$tmp_dir/$1.ext" \
        -out "$tmp_dir/$1.pem" 2>/dev/null
}

# serve NAME [OPTION..]: starts a server with that certificate, and sets $port
serve() {
    name=$1
    shift
    (cd "$tmp_dir/www" && exec env SSL_CERT_FILE=/dev/null openssl s_server -accept 127.0.0.1:0 -HTTP \
        -http_server_binmode -cert "../$name.pem" -key "../$name.key" "$@" \
        >"../$name.log" 2>&1) &
    servers="$servers $!"
    port=
    waited=0
    while [ -z "$port" ] && [ "$waited" -lt 200 ]; do
        sleep 0.02
        waited=$((waited + 1))
        port=$(sed -n 's/^ACCEPT .*:\([0-9]*\)$/\1/p' "$tmp_dir/$name.log" | head -1)
    done
}

ask() {
    got=$("$BIN" run "$tmp_dir/ask.axon" -- "$1" 2>&1 | sed "s/:$port/:PORT/")
}

cat >"$tmp_dir/ask.axon" <<'EOF'
/ std/io
/ std/os
/ std/http
/ std/str

| http.get(os.args()[0]) {
  $ r {
    $ start = str.slice(r.body, 0, 5)
    io.print("{r.status} {start} {r.body.len}")
  }
  ! e {
    io.print(e)
  }
}
EOF

openssl req -x509 -newkey ec -pkeyopt ec_paramgen_curve:P-256 -nodes -subj "/CN=axon test" \
    -not_before 20200101000000Z -not_after 21000101000000Z \
    -keyout "$tmp_dir/ca.key" -out "$tmp_dir/ca.pem" 2>/dev/null
certificate good 21000101000000Z "DNS:localhost,IP:127.0.0.1" &
certificate other 21000101000000Z "DNS:example.com,DNS:*.localhost" &
certificate old 20210101000000Z "DNS:localhost" &
wait

printf 'HTTP/1.1 200 OK\r\nContent-Length: 5\r\n\r\nhello' >"$tmp_dir/www/hello"
printf 'HTTP/1.1 200 OK\r\nContent-Length: 9\r\n\r\nhello' >"$tmp_dir/www/short"
{
    printf 'HTTP/1.1 200 OK\r\nContent-Length: 3000000\r\n\r\n'
    head -c 3000000 /dev/zero | tr '\0' 'x'
} >"$tmp_dir/www/long"

export SSL_CERT_FILE="$tmp_dir/ca.pem"
serve good
ask "https://localhost:$port/hello"
check name "200 ok(\"hello\") 5"
ask "https://127.0.0.1:$port/hello"
check ip_address "200 ok(\"hello\") 5"
ask "https://localhost:$port/long"
check long_body "200 ok(\"xxxxx\") 3000000"
ask "https://localhost:$port/short"
check cut_off "https://localhost:PORT/short: it hung up in the middle of its reply"
ask "http://localhost:$port/hello"
case $got in
*"200 "*) check no_https "an error" ;;
*) got=refused && check no_https refused ;;
esac
SSL_CERT_FILE=/dev/null
export SSL_CERT_DIR=/nowhere
ask "https://localhost:$port/hello"
SSL_CERT_FILE="$tmp_dir/ca.pem"
check unknown_authority "https://localhost:PORT/hello: its certificate is not valid: \
unable to get local issuer certificate"

serve other
ask "https://localhost:$port/hello"
check other_name "https://localhost:PORT/hello: its certificate is not valid: hostname mismatch"
ask "https://127.0.0.1:$port/hello"
check other_ip "https://127.0.0.1:PORT/hello: its certificate is not valid: IP address mismatch"

serve old
ask "https://localhost:$port/hello"
check expired "https://localhost:PORT/hello: its certificate is not valid: certificate has expired"

if [ "$failures" -ne 0 ]; then
    echo "$failures https tests failed"
    exit 1
fi
echo "$passed https tests passed"
