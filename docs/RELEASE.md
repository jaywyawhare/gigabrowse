# Making a release

For whoever ships the macOS app.

Two programs do it: `bundle` makes the application, `release` everything around it. Both are in `build/release/` after `make tool-bundle tool-release`.
The steps marked with **you** need a person: an account, money, or a decision.

## Once

1. **You**: join the Apple Developer Program (a yearly fee) and make a certificate "Developer ID Application" in Xcode or on developer.apple.com. It is then in
   the login keychain; `security find-identity -v -p codesigning` shows its name, `Developer ID Application: NAME (TEAM)`.
2. **You**: make an app-specific password at account.apple.com and give it to the notary tool, which keeps it in the keychain:
   `xcrun notarytool store-credentials NAME --apple-id ADDRESS --team-id TEAM`. No program of ours ever sees it.
3. **You**: decide where updates and crash reports go: an address with https for a static file (the notice), and one that takes a POST with text (the reports).
   Without the first a build never looks for updates, without the second it never sends a report. What the servers log is your promise to the users: keep no
   network addresses, and say so on the page that `about:privacy` becomes.
4. Make the key that signs updates: `release keys KEYFILE`. It prints the public key, which goes into every build. **You**: keep KEYFILE off this computer (a
   USB stick, a password manager), twice. Whoever has it can give every user a program; if it is lost, no copy out there can be updated any more.
5. **You**: read `about:privacy` as the one who answers for it.

## Each version

    # include/appinfo.h: APP_VERSION. Then:
    make tool-release profile app && mkdir -p out        # tests what `make app` made, build/app/browser
    B=build/release; ID="Developer ID Application: NAME (TEAM)"
    $B/bundle --update-url=https://HOST/notice --update-key=PUBLIC --crash-url=https://HOST/crash --sign="$ID" build/app/browser out/
    $B/release image out/*.app out/app.dmg --sign="$ID"
    $B/release notarize out/app.dmg out/*.app --profile=NAME
    $B/release pack out/*.app out/VERSION.package
    $B/release notice KEYFILE out/VERSION.package out/notice --version=VERSION --serial=N
    $B/release check PUBLIC out/notice out/VERSION.package

Then put `VERSION.package` beside `notice` on the server: the package first, the notice last. The image is for people who do not have the browser yet.

- `make app` compiles the browser as a whole, in `build/app`: ThinLTO, and a profile that says which branches are taken and which functions a launch needs.
  `make profile` makes that profile: it builds a browser that counts (`build/train`), has `tools/train.c` load, scroll and run the benchmark pages and
  the demo pages in it, and keeps the result in `build/profile`. No page from the network is in it. `make app` does it by itself where there is none. An old profile does no harm: functions
  that changed since are compiled without. Tests and tools use the everyday build.
- `--serial` goes up by one with every notice, also when the version stays. A browser refuses a notice with a lower number than it has seen, so an old one
  cannot be played back to it.
- A notice is good for 90 days (`--days`), so that nobody can hold users on an old version by repeating it for ever. Sign one again before that, with a new serial number.
- `notarize --dry-run` prints the commands and runs none.
- `image` arranges the window of the disk without the Finder: `tools/diskimage.h` draws the picture and the icon and writes the `.DS_Store`. While it works the disk is
  mounted beside `OUT.dmg`, hidden from the Finder. The picture has a middle tone, as the Finder shows one and the same in light and dark, with black or white names on it.
- The application holds the browser, `Contents/MacOS/gigabrowse`, and the programs of its confined processes in `Contents/Helpers`: `browser-child`, `-jit`, `-gpu` and `-net` (`docs/SANDBOX.md`).
  `bundle` signs the second one first, with the same certificate and no exceptions, and takes it from beside the first.
- The hardened runtime is on. What it is told to allow is the list `rights` in `tools/bundle.c`; each entry there needs a reason.

## Lists of dangerous sites

Their makers do not sign them. With `--lists-url=FOLDER` (and `--update-key`) a build fetches `FOLDER/threats` and `FOLDER/phishing` and takes only what your key has
signed. **You** have to serve them then, and sign them anew each day: `release list KEYFILE threats FILE out/threats --serial=N`, the same for `phishing`, where FILE is the
list as it came from the address in `src/shell/danger_lists.c`. The number goes up with each version, an older one is refused, and a list is good for 30 days
(`--days`). Without the option the lists come from their makers, unsigned. Serve the two signed files from one folder of any static HTTPS server,
under the names `threats` and `phishing`; KEYFILE is the one from `release keys` and stays off that server (`chmod 600`). A build with `--lists-url` takes nothing
that your key did not sign, and with no usable key it takes no list at all. `bundle` refuses a folder that is not HTTPS and a key that is not 64 hex digits.

## When a version is bad

Withdraw it: sign a notice for the older version with `--from=BAD`. Only copies that have BAD go back to the older one, and copies that have not fetched BAD
yet do not. A version that does not start needs nothing: the browser goes back by itself after two tries and does not take that version again.

## What the browser does with it

The request for the notice is a GET without cookies, referrer, version or number. The notice names the application, the platform, the version, the size and the
SHA-512 of the package, and is signed with Ed25519; `src/shell/package.c` reads it and decides. The package is unpacked beside the application, where
macOS checks its signature, its identifier and, when we are signed by a team, that the same team signed it. The restart exchanges the two folders in one step
(`src/shell/update_stage_mac.c`), and the old one stays until the new one has run for ten seconds. A version that waits is offered
once more at each start, and is deleted when another one has been installed by hand meanwhile. Both folders have to be on one disk that the user may write to; from a disk
image, or in a folder of an administrator, no update can be made, and the settings say so when one is tried.

## A new name

`include/appinfo.h` is the only file to change. Set `APP_FOLDER_WAS` to the old value of `APP_FOLDER`: at the first start the folder of the profile is renamed in
one step, and a link with the old name stays, so that an older copy still finds it. Nothing is moved while another copy uses the profile or when both folders
exist. `APP_ID` is different: macOS sees another application. The user has to choose it as the default browser again, permissions (Full Disk Access) are asked again, and a copy with the
old identifier refuses the new one as an update, so a new identifier has to come with a new download.
