self:
{
  config,
  lib,
  pkgs,
  ...
}:
let
  cfg = config.services.gpiblood;
  usbGroup = "gpiblood-usb";
  isLoopback = lib.hasPrefix "127." cfg.listenAddress || lib.hasPrefix "[::1]:" cfg.listenAddress;
  products = [
    "0007"
    "0107"
    "0518"
    "0718"
  ];
in
{
  options.services.gpiblood = {
    enable = lib.mkEnableOption "gpiblood GPIB HTTP service on 127.0.0.1:4880";
    package = lib.mkOption {
      type = lib.types.package;
      default = self.packages.${pkgs.stdenv.hostPlatform.system}.gpiblood;
      defaultText = lib.literalExpression "gpiblood.packages.\${pkgs.stdenv.hostPlatform.system}.gpiblood";
      description = "The gpiblood executable to run.";
    };
    listenAddress = lib.mkOption {
      type = lib.types.str;
      default = "127.0.0.1:4880";
      example = "0.0.0.0:4880";
      description = "Socket address and port (`addr:port` or `[addr]:port`) for gpiblood to listen on.";
    };
    firmwareFile = lib.mkOption {
      type = lib.types.nullOr lib.types.path;
      default = null;
      example = "/etc/gpiblood/82357a_fw.hex";
      description = "Absolute path to an Intel HEX firmware file to override the built-in 82357A firmware or supply firmware for an 82357B. Supply a string to keep the file outside the Nix store.";
    };
  };

  config = lib.mkIf cfg.enable {
    users.groups.${usbGroup} = { };
    services.udev.extraRules = lib.concatMapStringsSep "\n" (pid: ''
      SUBSYSTEM=="usb", ENV{DEVTYPE}=="usb_device", ATTR{idVendor}=="0957", ATTR{idProduct}=="${pid}", GROUP="${usbGroup}", MODE="0660"
    '') products;

    systemd.services.gpiblood = {
      description = "gpiblood local USB-GPIB HTTP server";
      wantedBy = [ "multi-user.target" ];
      after = [ "systemd-udevd.service" ];
      serviceConfig = {
        ExecStart =
          lib.getExe cfg.package
          + lib.optionalString (
            cfg.listenAddress != "127.0.0.1:4880"
          ) " --listen ${lib.escapeShellArg cfg.listenAddress}"
          + lib.optionalString (cfg.firmwareFile != null) " --fw %d/firmware.hex";
        LoadCredential = lib.optional (
          cfg.firmwareFile != null
        ) "firmware.hex:${toString cfg.firmwareFile}";
        DynamicUser = true;
        SupplementaryGroups = [ usbGroup ];
        DevicePolicy = "closed";
        DeviceAllow = [ "char-usb_device rw" ];
        Restart = "on-failure";
        RestartSec = "10s";
        NoNewPrivileges = true;
        CapabilityBoundingSet = "";
        PrivateTmp = true;
        ProtectHome = true;
        ProtectSystem = "strict";
        ProtectKernelTunables = true;
        ProtectKernelModules = true;
        ProtectControlGroups = true;
        RestrictAddressFamilies = [
          "AF_INET"
          "AF_INET6"
          "AF_UNIX"
          "AF_NETLINK"
        ];
      }
      // lib.optionalAttrs isLoopback {
        IPAddressDeny = "any";
        IPAddressAllow = "localhost";
      };
    };
  };
}
