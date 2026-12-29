set -e; cd /k/src
export ARCH=arm64 LLVM=1 KBUILD_BUILD_VERSION=6-ztos
grep '^CONFIG_LOCALVERSION=' .config; make -s olddefconfig
nice make -j14 > /k/build.log 2>&1 || { grep -nE "rror|not found" /k/build.log | tail; exit 1; }
rm -rf /k/out; nice make -s -j14 INSTALL_MOD_PATH=/k/out INSTALL_MOD_STRIP=1 modules_install >> /k/build.log 2>&1 || { tail -5 /k/build.log; exit 1; }
cat include/config/kernel.release; ls -la arch/arm64/boot; ls /k/out/lib/modules
