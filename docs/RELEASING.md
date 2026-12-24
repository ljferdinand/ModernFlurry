# Releasing ModernFlurry

Two workflows build ModernFlurry, both on GitHub-hosted runners (`windows-latest` and
`macos-15`, which is Apple Silicon):

| Workflow | Runs on | Makes |
|---|---|---|
| `.github/workflows/ci.yml` | every push to `main`, every pull request | a build and a test run on both platforms; short-lived artifacts for checking |
| `.github/workflows/release.yml` | a version tag, `v*` | a **draft** GitHub Release with both platforms' binaries, their debug symbols and checksums |

Nothing is published automatically: a release stays a draft until it is checked and
published by hand.

## Making a release

1. Make sure `main` is green in CI, and try the CI artifacts on real hardware.
2. Tag the commit and push the tag:

   ```sh
   git tag -a v1.1.0 -m "ModernFlurry 1.1.0"
   git push origin v1.1.0
   ```

3. When the Release workflow finishes, open the draft under **Releases**. Check that it
   has `ModernFlurry.scr`, `ModernFlurry-macOS-arm64.dmg`, both symbol files and
   `SHA256SUMS.txt`, and that its notes say how the Mac build was signed.
4. Download both binaries and install them as a user would (docs/INSTALL.md): the `.scr`
   by right-click, Install; the DMG on a Mac that has never had a local build installed.
5. Optionally press **Generate release notes**, edit the text, and **Publish release**.

To rebuild a tag's draft, delete the draft (not the tag), then run the Release workflow
from that tag with **Run workflow** and the tag chosen under **Use workflow from**.

## Version and build numbers

The build label is `v<major>.<minor>.<build> (<hash>)`. Major and minor are set in
`CMakeLists.txt`; the build number is the count of commits (`git rev-list --count HEAD`),
which is why every checkout in CI fetches the whole history. The tag's name is for
people; the label inside the binaries comes from the commit.

## Signing

### macOS

Without signing secrets the Mac build is signed ad hoc and not notarized. It runs, but
macOS stops a downloaded copy until it is allowed under **System Settings -> Privacy &
Security -> Open Anyway**, and the draft's notes say so. For a build that opens normally,
add these secrets to an environment named `release` (**Settings -> Environments**):

| Secret | What |
|---|---|
| `MACOS_CERTIFICATE_P12` | a **Developer ID Application** certificate with its private key, exported as `.p12` and base64-encoded (`base64 -i cert.p12 \| pbcopy`) |
| `MACOS_CERTIFICATE_PASSWORD` | the password the `.p12` was exported with |
| `MACOS_SIGN_IDENTITY` | the identity's name, `Developer ID Application: Name (TEAMID)` |
| `NOTARY_KEY_P8` | an App Store Connect API key (`.p8`, with the Developer role), base64-encoded |
| `NOTARY_KEY_ID` | that key's ID |
| `NOTARY_ISSUER_ID` | the issuer ID shown with it |

The workflow imports the certificate into a temporary keychain, builds with that
identity, re-signs the app and extension with a secure timestamp (passing the
entitlements again, as `CMakeLists.txt` explains), checks that the extension kept its
sandbox entitlement, packages the DMG, notarizes and staples it, and deletes the keychain.
Giving the `release` environment required reviewers means no tag can use the
certificate without approval.

### Windows

The `.scr` is not code-signed, so SmartScreen may ask before it first runs ("More info",
then "Run anyway"), until a release has been downloaded enough for Windows to recognize
it. Signing would need a code-signing certificate or a signing service such as Azure
Trusted Signing; the workflow has no step for it yet.

## Checking a download

Each release has `SHA256SUMS.txt`. On macOS, `shasum -a 256 -c SHA256SUMS.txt`, or on
Windows, `Get-FileHash ModernFlurry.scr` and compare.

## Debug symbols

`ModernFlurry.pdb` (Windows) and `ModernFlurry-macOS-arm64-dSYMs.zip` (macOS) match the
binaries in the same release. Keep them with it: a crash report from someone's machine
can only be read with the symbols from the build they ran.

## Security notes

- The workflows run only on GitHub-hosted runners. Never add a self-hosted runner to a
  public repository: anyone can open a pull request, and its code would run there.
- `ci.yml` uses no secrets and has read-only permissions, so pull requests from forks
  run exactly as everyone else's do. Only `release.yml`'s last job can write, and only
  to create the draft.
- The actions are pinned to major versions (`@v4`). Pinning them to full commit hashes
  is stricter, at the cost of updating them by hand.
