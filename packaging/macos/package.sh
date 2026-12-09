#!/bin/zsh
# SPDX-License-Identifier: Apache-2.0
# Builds a signed (and optionally notarized) "Share Watching App.app" and .dmg.
#
#   packaging/macos/package.sh
#
# Environment (all optional):
#   QT_DIR             official Qt kit, e.g. ~/Qt/6.12.1/macos (default: the newest under ~/Qt).
#                      Homebrew's Qt is not suitable: it depends on other Homebrew libraries.
#   SWA_SIGN_IDENTITY  codesign identity (default: the only "Developer ID Application" one;
#                      "-" signs ad hoc, for testing the packaging without a certificate)
#   NOTARY_PROFILE     notarytool keychain profile; without it notarization is skipped. Create once:
#                        xcrun notarytool store-credentials <profile> --apple-id <id> --team-id <team>
#   NOTARY_KEY_PATH    App Store Connect API key (.p8) for notarytool, used instead of NOTARY_PROFILE
#   NOTARY_KEY_ID      key ID for NOTARY_KEY_PATH (required with it)
#   NOTARY_ISSUER_ID   issuer ID for a team key (optional, for individual keys)
#   SWA_BUNDLE_ID      default com.neuralpulselabs.ShareWatchingApp
#   SWA_ARCHS          default "arm64;x86_64"
#
# Output: build-mac-package/dist/
set -euo pipefail

here=${0:A:h}
root=${here:h:h}
work=$root/build-mac-package
build=$work/build
dist=$work/dist
app="$dist/Share Watching App.app"
contents="$app/Contents"
bundle_id=${SWA_BUNDLE_ID:-com.neuralpulselabs.ShareWatchingApp}
version=$(head -n1 "$root/version.txt")

die() { print -u2 "package.sh: $*"; exit 1; }
step() { print "\n==> $*"; }

qt=${QT_DIR:-}
if [[ -z $qt ]]; then
  kits=($HOME/Qt/6.*/macos(N/nOn))
  (( $#kits )) || die "no Qt kit under ~/Qt; set QT_DIR to an official Qt 6 macOS kit"
  qt=$kits[1]
fi
[[ -x $qt/bin/macdeployqt ]] || die "no macdeployqt in $qt/bin"

identity=${SWA_SIGN_IDENTITY:-}
if [[ -z $identity ]]; then
  found=(${(f)"$(security find-identity -v -p codesigning | sed -n 's/.*"\(Developer ID Application: .*\)"$/\1/p' | sort -u)"})
  (( $#found == 1 )) && [[ -n $found[1] ]] || die "expected exactly one Developer ID Application identity; set SWA_SIGN_IDENTITY"
  identity=$found[1]
fi
# Credentials for notarytool: a keychain profile, or an API key file (CI), or neither (no notarization).
notary=${NOTARY_PROFILE:-}
notary_auth=()
if [[ -n $notary ]]; then
  notary_auth=(--keychain-profile "$notary")
elif [[ -n ${NOTARY_KEY_PATH:-} ]]; then
  [[ -n ${NOTARY_KEY_ID:-} ]] || die "NOTARY_KEY_PATH needs NOTARY_KEY_ID"
  notary_auth=(--key "$NOTARY_KEY_PATH" --key-id "$NOTARY_KEY_ID")
  if [[ -n ${NOTARY_ISSUER_ID:-} ]]; then notary_auth+=(--issuer "$NOTARY_ISSUER_ID"); fi
fi
[[ $identity == - && $#notary_auth -gt 0 ]] && die "an ad hoc signature cannot be notarized"

# The app needs at least the macOS version Qt was built for.
min_macos=$(otool -l "$qt/lib/QtCore.framework/QtCore" | awk '$1 == "minos" { print $2; exit }')

# Environment, not -D: the built-in indicator modules are built by a nested cmake run.
export MACOSX_DEPLOYMENT_TARGET=$min_macos
export CMAKE_OSX_ARCHITECTURES=${SWA_ARCHS:-"arm64;x86_64"}

step "Building $version with $qt (macOS $min_macos+, $CMAKE_OSX_ARCHITECTURES)"
pgrep -qf "$app/Contents/MacOS/" && die "quit the app running from $dist first"
# Not the dist folder itself: Finder can recreate .DS_Store in it while rm is deleting it.
rm -rf "$build" "$app" $dist/*.dmg(N)
cmake -S "$root" -B "$build" -G Ninja -DCMAKE_BUILD_TYPE=Release "-DCMAKE_PREFIX_PATH=$qt" \
  -DSWA_BUILD_TESTS=OFF -DSWA_QTKEYCHAIN=FETCH
cmake --build "$build"

step "Assembling the bundle"
bin=$build/bin
mkdir -p "$contents/MacOS" "$contents/Resources"
cp "$bin/ShareWatchingApp" "$contents/MacOS/"
# Contents/MacOS may hold only code, so the data trees go to Resources (see base::Paths).
cp -R "$bin/share" "$bin/sdk" "$contents/Resources/"
cp "$bin/LICENSE" "$bin/NOTICE" "$bin/THIRD_PARTY_NOTICES.md" "$contents/Resources/"
sed -e "s/@BUNDLE_ID@/$bundle_id/" -e "s/@VERSION@/$version/g" -e "s/@MIN_MACOS@/$min_macos/" \
  "$here/Info.plist.in" > "$contents/Info.plist"
plutil -lint "$contents/Info.plist" >/dev/null

step "Copying Qt into the bundle"
"$qt/bin/macdeployqt" "$app" "-libpath=$bin" "-libpath=$qt/lib"

# Every Mach-O file except static libraries.
macho_files() {
  find "$app" -type f ! -name '*.a' -print0 | while IFS= read -r -d '' f; do
    [[ $(file -b "$f") == Mach-O* ]] && print -r -- "$f"
  done
  return 0
}
binaries=(${(f)"$(macho_files)"})

# Drop build-machine search paths, then check nothing still points outside the bundle or the system.
for f in $binaries; do
  for rpath in ${(f)"$(otool -l "$f" | awk '$1 == "cmd" { r = ($2 == "LC_RPATH") } r && $1 == "path" { print $2 }' | sort -u)"}; do
    [[ $rpath == /* ]] && install_name_tool -delete_rpath "$rpath" "$f"
  done
  outside=$(otool -L "$f" | awk '/^\t/ { print $1 }' | grep -Ev '^(@|/usr/lib/|/System/)' || true)
  [[ -z $outside ]] || die "$f depends on files outside the bundle:\n$outside"
done

step "Signing as $identity"
sign=(codesign --force --options runtime --sign "$identity")
[[ $identity == - ]] || sign+=(--timestamp)
# Inside out: loose binaries, then frameworks, then the app (which carries the entitlements).
for f in $binaries; do
  [[ $f == *.framework/* || $f == "$contents/MacOS/ShareWatchingApp" ]] || $sign "$f"
done
for fw in "$contents"/Frameworks/*.framework(N); do
  $sign "$fw"
done
$sign --entitlements "$here/entitlements.plist" "$app"
codesign --verify --deep --strict "$app"

notarize() {
  local out id try
  out=$(xcrun notarytool submit "$1" "${notary_auth[@]}" --wait 2>&1) || true
  print -r -- "$out"
  id=$(print -r -- "$out" | awk '$1 == "id:" { print $2; exit }')
  # Apple's service can fail while we wait for an upload it already has: wait again, don't resubmit.
  for try in 1 2 3; do
    [[ -z $id || $out == *"status: "(Accepted|Invalid|Rejected)* ]] && break
    print "No result for $id yet; waiting again ($try/3)"
    sleep 60
    out=$(xcrun notarytool wait "$id" "${notary_auth[@]}" 2>&1) || true
    print -r -- "$out"
  done
  [[ $out == *"status: Accepted"* ]] ||
    die "notarization not accepted; see: xcrun notarytool log ${id:-<id>} (same credentials)"
}

if (( $#notary_auth )); then
  step "Notarizing the app"
  ditto -c -k --keepParent "$app" "$work/notarize.zip"
  notarize "$work/notarize.zip"
  rm "$work/notarize.zip"
  xcrun stapler staple "$app"
fi

step "Creating the disk image"
dmg=$dist/ShareWatchingApp-$version-macos.dmg
staging=$work/dmg
rm -rf "$staging"
mkdir -p "$staging"
ditto "$app" "$staging/${app:t}"
ln -s /Applications "$staging/Applications"
hdiutil create -quiet -volname "Share Watching App" -srcfolder "$staging" -format UDZO -ov "$dmg"
rm -rf "$staging"
[[ $identity == - ]] || codesign --force --timestamp --sign "$identity" "$dmg"

if (( $#notary_auth )); then
  step "Notarizing the disk image"
  notarize "$dmg"
  xcrun stapler staple "$dmg"
  spctl --assess --type execute --verbose "$app"
else
  print "\nNo notary credentials (NOTARY_PROFILE or NOTARY_KEY_PATH): signed but NOT notarized; other Macs will block it."
fi

step "Done: $dmg"
