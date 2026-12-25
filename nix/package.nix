{
  lib,
  clangStdenv,
  buildBloodPackage,
  blood,
  libusb1,
}:
let
  pname = "gpiblood";
  version = "0.1.0";
  src = lib.fileset.toSource {
    root = ../.;
    fileset = lib.fileset.unions [
      ../package.blood
      ../package.lock
      ../src
      ../c
      ../firmware
    ];
  };
  deps =
    (buildBloodPackage {
      inherit pname version src;
      depsHash = "sha256-LcgyigYr6m3MhFY7ddbNOvQeWPYXiCHJ7a1GagPz5ZU=";
    }).bloodDeps;
in
clangStdenv.mkDerivation {
  inherit pname version;
  # Blood requires package caches to be owned by the build user, even offline.
  srcs = [
    src
    deps
  ];
  sourceRoot = "source";
  strictDeps = true;
  nativeBuildInputs = [ blood ];
  buildInputs = lib.optional clangStdenv.hostPlatform.isLinux libusb1;

  configurePhase = ''
    runHook preConfigure
    export HOME="$TMPDIR/home"
    mkdir -p "$HOME"
    export BLOOD_PKG_CACHE="$(cd ../${deps.name} && pwd)"
    export BLOOD_CC="${lib.getExe clangStdenv.cc}"
    export BLOOD_DIRECT_LD=0
    export BLOOD_OFFLINE=1
    blood pkg fetch --offline
    runHook postConfigure
  '';
  buildPhase = ''
    runHook preBuild
    blood build -o gpiblood
    runHook postBuild
  '';
  doCheck = true;
  checkPhase = ''
    runHook preCheck
    blood test
    ./gpiblood --schema > openapi.json
    runHook postCheck
  '';
  installPhase = ''
    runHook preInstall
    install -Dm755 gpiblood "$out/bin/gpiblood"
    install -Dm644 openapi.json "$out/share/gpiblood/openapi.json"
    runHook postInstall
  '';
  meta.mainProgram = pname;
}
