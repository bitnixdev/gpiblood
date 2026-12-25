{
  self,
  pkgs,
  nixpkgs,
}:
let
  inherit (nixpkgs) lib;
  system =
    if pkgs.stdenv.hostPlatform.isLinux then pkgs.stdenv.hostPlatform.system else "x86_64-linux";
  evaluate =
    settings:
    (lib.nixosSystem {
      inherit system;
      modules = [
        self.nixosModules.default
        {
          services.gpiblood = settings;
          system.stateVersion = "25.11";
        }
      ];
    }).config;
  off = evaluate { };
  on = evaluate { enable = true; };
  fw = evaluate {
    enable = true;
    firmwareFile = "/etc/gpiblood/adapter.hex";
  };
  net = evaluate {
    enable = true;
    listenAddress = "0.0.0.0:9000";
  };
  service = on.systemd.services.gpiblood.serviceConfig;
  withFw = fw.systemd.services.gpiblood.serviceConfig;
  withNet = net.systemd.services.gpiblood.serviceConfig;
in
assert !(off.systemd.services ? gpiblood);
assert service.DynamicUser && service.LoadCredential == [ ];
assert service.ExecStart == lib.getExe self.packages.${system}.gpiblood;
assert service.IPAddressAllow == "localhost";
assert withFw.ExecStart == service.ExecStart + " --fw %d/firmware.hex";
assert withFw.LoadCredential == [ "firmware.hex:/etc/gpiblood/adapter.hex" ];
assert lib.hasInfix "LoadCredential=firmware.hex:/etc/gpiblood/adapter.hex"
  fw.systemd.units."gpiblood.service".text;
assert withNet.ExecStart == service.ExecStart + " --listen 0.0.0.0:9000";
assert !(withNet ? IPAddressDeny);
assert lib.all (pid: lib.hasInfix ''ATTR{idProduct}=="${pid}"'' on.services.udev.extraRules) [
  "0007"
  "0107"
  "0518"
  "0718"
];
pkgs.runCommand "gpiblood-module-check" { } "touch $out"
