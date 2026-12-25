# gpiblood

A standalone HTTP server for Agilent/Keysight 82357A/B USB–GPIB adapters.
One process owns one bus. Clients use numeric addresses, unversioned OpenAPI
discovery and server-side decoding without installing a GPIB driver.

## Run

The flake supports x86-64 and AArch64 Linux (libusb) and Apple Silicon macOS
(IOKit). From the project root:

```sh
nix run . -- --schema     # Print OpenAPI without touching USB
nix run .                 # Serve on http://127.0.0.1:4880/ (auto-loads 82357A firmware if needed)
nix run . -- --listen 0.0.0.0:4880
nix run . -- --fw /path/to/adapter.hex
```

For development, `nix develop` supplies Blood and the platform toolchain.
Run `blood test` for mock USB and HTTP tests, or `blood build -o gpiblood`.
`nix build` installs `bin/gpiblood` and `share/gpiblood/openapi.json`;
`nix flake check` also evaluates the NixOS module.

Starting the server takes control of the bus (IFC and REN). Stop other
controllers first. The adapter stays open until shutdown. Use Ctrl-C to stop.
Only trusted clients should have access: any command, even a query, can change
physical outputs. By default the server binds `127.0.0.1:4880`, checks `Host`,
rejects `Origin`, and does not authenticate clients. Pass `--listen addr:port`
(or `[addr]:port`) to bind another interface or port on a trusted network;
browser `Origin` requests remain rejected.

## NixOS

Add the project as a flake input, e.g. `inputs.gpiblood.url = "path:/absolute/path/to/gpiblood";`.
Include the module in your NixOS configuration:

```nix
{
  imports = [ inputs.gpiblood.nixosModules.default ];
  services.gpiblood = {
    enable = true;
    # listenAddress = "0.0.0.0:4880";
    # firmwareFile = "/etc/gpiblood/82357a_fw.hex";
  };
}
```

Here `inputs` is the enclosing flake's input set. The module uses the pinned
package unless you set `services.gpiblood.package`. It grants a dynamic
service user USB access through udev rules limited to the four documented
adapter IDs (before and after firmware upload). No firewall ports are opened.
If an uninitialized 82357A (`0957:0007`) is attached, `gpiblood` automatically
loads its bundled firmware before opening the bus. To override it or supply
firmware for an 82357B, set `firmwareFile` (received as a systemd credential;
use an absolute string path rather than a Nix path literal to keep it out of
the store).

After switching, reconnect an already attached adapter to apply the udev
permissions. The service retries failed startups every ten seconds. Use
`journalctl -u gpiblood` to diagnose startup, and restart the service after
replacing an adapter. Stop it before using another bus controller.

## Discovery

```sh
base=http://127.0.0.1:4880
curl "$base/"
curl "$base/openapi.json"
curl "$base/bus"
curl "$base/devices"
curl "$base/devices/24"
```

Follow the links from `/`. Refresh the OpenAPI document when `schema_hash`
changes. Device links depend on cached identity, not the schema hash.
GET requests never touch the bus. Use any primary address 1–30 directly
(0 is the controller); no scan or profile required.

**Optional:** `curl -X POST "$base/devices/scan"` sends `*IDN?` to every
address and replaces the in-memory cache. Only successful nonempty text
responses appear. Silence is not proof of absence. Avoid scanning instruments
that cannot accept SCPI, or while a response is pending. Refresh after swapping
instruments. E4433B identities advertise optional PUTs to `waveforms/{name}`
(ARBI IQ bytes) and `bitstreams/{name}` (MSB first). Check installed options
before uploading. These operations overwrite named memory and consume the
SCPI error queue. Use Content-Type application/octet-stream.

## Transactions

```sh
curl --json '{"command":"*IDN?"}' "$base/devices/24/query"
curl --json '{"command":":TRAC:DATA? TRACE1","decode":{"format":"ascii","type":"f64"}}' \
  "$base/devices/18/query"
curl --json '{"operations":[
  {"write":":FORM REAL,32"},
  {"query":":TRAC:DATA? TRACE1","decode":{"format":"ieee488.2","type":"f32","endian":"big"}}
]}' "$base/devices/18/batch"
curl --json '{"command":":WAV:DATA?"}' -H 'Accept: application/octet-stream' \
  "$base/devices/18/query" -o trace.bin
```

Use commands appropriate to the instrument. A text command gets LF if missing.
For exact bytes POST to `write` with Content-Type application/octet-stream.
For pending data POST to `read`. Separate HTTP requests may interleave: use
`query` or a batch (up to 16 operations, including `{"read":true}`).
The server validates the batch first, then executes it serially. A bus or
decoding error stops execution; earlier effects **are not rolled back**.
A scan or slow instrument blocks other requests. Don't blindly retry writes.

Default reads return `{"response":"..."}` (trimmed UTF-8). A decoder returns
`{"values":[...],"count":...}`; batches return ordered `results`. For binary
measurements choose raw or IEEE 488.2 definite-length blocks, specify type
and byte order, and optionally apply `value * scale + offset`. For exact bytes
including any block headers use Accept: application/octet-stream without a
decoder. Limits: 1 MiB per request body or instrument read, 262144 elements
per decoded array. Incomplete transfers, malformed blocks and nonfinite
measurements fail rather than returning partial data.
