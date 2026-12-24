{
  description = "gpiblood — local HTTP access to USB-GPIB instruments";

  inputs = {
    nixpkgs.url = "github:NixOS/nixpkgs/nixos-unstable";
    blood = {
      url = "github:jasonrm/blood/dev";
      inputs.nixpkgs.follows = "nixpkgs";
    };
  };

  outputs =
    {
      self,
      nixpkgs,
      blood,
    }:
    let
      inherit (nixpkgs) lib;
      systems = [
        "aarch64-darwin"
        "aarch64-linux"
        "x86_64-linux"
      ];
      each =
        f:
        lib.genAttrs systems (
          system:
          f (
            import nixpkgs {
              inherit system;
              overlays = [ blood.overlays.default ];
            }
          )
        );
    in
    {
      packages = each (pkgs: rec {
        default = gpiblood;
        gpiblood = pkgs.callPackage ./nix/package.nix { };
      });
      checks = each (pkgs: {
        inherit (self.packages.${pkgs.stdenv.hostPlatform.system}) gpiblood;
        module = import ./nix/module-check.nix { inherit self pkgs nixpkgs; };
      });
      devShells = each (pkgs: {
        default = pkgs.mkShell.override { stdenv = pkgs.clangStdenv; } {
          packages = [
            pkgs.blood
            pkgs.nixfmt
          ]
          ++ lib.optional pkgs.stdenv.hostPlatform.isLinux pkgs.libusb1;
          BLOOD_CC = lib.getExe pkgs.clangStdenv.cc;
          BLOOD_DIRECT_LD = "0";
        };
      });
      formatter = each (pkgs: pkgs.nixfmt);
      nixosModules.default = import ./nix/module.nix self;
    };
}
