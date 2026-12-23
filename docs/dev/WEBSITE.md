# RecompileX project website

The static project website is maintained in `website/`. It has no build
framework, JavaScript runtime, remote font, analytics, tracking pixel or
third-party asset dependency. Its images, stylesheet and favicon are local.
The site is designed for
`https://icbto09.github.io/RecompileX/`; its internal asset paths are relative
so they also work under GitHub Pages' repository base path.

## Review locally

From the repository root, run:

```bash
python3 -m http.server 8000 --directory website
```

Open `http://127.0.0.1:8000/`. The website regression test checks local link
targets, required content, attribution, privacy constraints and responsive
breakpoints:

```bash
python3 tools/tests/test_recompilex_website.py
```

The integrated artifact is assembled and checked with:

```bash
python3 tools/prepare_pages.py --artifact build-wasm/web --website website
python3 tools/tests/test_pages_artifact.py
```

## GitHub Pages artifact and deployment

The existing `.github/workflows/pages.yml` remains the sole Pages publisher.
It builds the release converter and matching libraries, creates the progress,
history and badge resources, stages the input mapper, uploads one Pages
artifact and deploys it. `tools/prepare_pages.py` integrates the homepage into
that artifact: the homepage and `assets/` occupy the root, the converter stays
intact under `/converter/`, and progress, history, badges and `input-mapper/`
stay at their existing routes. Only the converter's two progress links change
to `../progress.html` and `../history.html`; its worker, WebAssembly module,
release manifest and library URLs retain their relative layout.

GitHub still classifies `icbto09/RecompileX` as a fork of `boykopovar/AnyPS5`.
The first manually authorized Pages run, #5 at commit
`d89ac6542116ef8f122782f43007cd1524a67039`, completed with both `pages` and
`deploy` skipped. The inherited `!github.event.repository.fork` job condition
rejected the repository before checkout or artifact assembly. The workflow-run
record confirms this result.

The corrected policy is deterministic and manual-only for RecompileX. Its
Pages job runs only when the repository is exactly `icbto09/RecompileX`, the
event is `workflow_dispatch`, and the `deploy_recompilex_website` checkbox is
true. The checkbox remains required and defaults to false. Push, schedule,
release and workflow-completion events skip the Pages job before runner
allocation; a manual run without the checkbox also skips. The artifact
assembly step has the same repository, event and checkbox guard. There is no
live-page marker or automatic layout detection. RecompileX's `pages-progress`
job is explicitly excluded and cannot dispatch Pages automatically. Other
forks remain blocked, while the existing non-fork upstream Pages policy and
its success check for `workflow_run` remain intact. No repository fork or
parent setting is changed.

The lowest-maintenance and lowest-cost design is to reuse the current Ubuntu
Pages job, release download, artifact upload, deploy job and full-SHA-pinned
Actions. It adds no runner, hosted provider, native build or deployment
permission. Existing workflow permissions remain `contents: read` for build
and `contents: read`, `pages: write`, `id-token: write` for deployment.
Automatic website updates are intentionally disabled for RecompileX until the
user separately authorizes them.

The homepage source and local assets do not fetch release artifacts. The
converter still needs a matching upstream `web-<tag>.zip` and Linux/Windows
PRX archives; `tools/build_web.py --release` checks their GitHub-published
SHA-256 digests and release revision. The artifact assembler independently
checks the converter file set, both library hashes, archive contents, source
revision and local routes. If an upstream asset is missing or invalid, the
Pages job fails before artifact upload and deploy, leaving the currently
published Pages site in place. This failure path is covered by the existing
release tests and the new assembly checks. The current AnyPS5 release is
`v0.1.6`; the required `web-v0.1.6.zip`, `prx-linux-v0.1.6.zip` and
`prx-windows-v0.1.6.zip` assets are published and the converter release is
available. Their published SHA-256 digests are:

| Asset | SHA-256 |
| --- | --- |
| `web-v0.1.6.zip` | `68cb32f6dce742f0f8a3df4b237657e391116bc5d75d30213e2308a0336db020` |
| `prx-linux-v0.1.6.zip` | `70b9aeb3e684cff8cf56909214974fcf053f6d60324a76473b45bc62aabe2b7c` |
| `prx-windows-v0.1.6.zip` | `9d954b01ef723e7b07be51cae78285b6cdaf171665845af9aded1f7f218e3a0a` |

The failed Pages run showed that a release's source revision may be absent
from the fork checkout. `build_web.py` now retrieves only that exact commit
from the fixed upstream URL into a temporary bare repository, verifies the
commit ID and parses `WEB_FILES` with AST; downloaded code is never executed,
and RecompileX refs are unchanged. Run `bash tools/preflight_pages.sh` from
the repository root to mirror release download, progress, mapper, history and
homepage assembly locally. It never uploads or deploys. It reports the stage
that fails. Run `bash tools/preflight_pages.sh /tmp/rx-pages` to retain the
assembled artifact for inspection.

The preflight mirrors all local Pages assembly steps: matching converter and
library release retrieval, progress/open-PR estimate handling, mandatory
shader-source scan, mapper staging, history generation and website assembly.
The workflow's read-only `GITHUB_TOKEN` is needed for authenticated GitHub API
requests in Actions; in WSL, export a token with public repository read access
as both `GITHUB_TOKEN` and `GH_TOKEN` if rate limits require it. No Pages
upload/deploy action is part of the script. The workflow itself additionally
uploads the assembled artifact and deploys it using the existing minimal Pages
permissions; those hosted steps are not exercised by local preflight.

The checkout supports offline tests for source revision retrieval, including
malformed IDs, failed fetch, commit mismatch and temporary-directory cleanup.
Cloud GitHub requests remain blocked by the managed proxy on port 8080, so the
published release download and complete real-asset preflight must still be
run from WSL. Passing synthetic assembly tests is not deployment validation.

The live upstream converter also remains at
https://boykopovar.github.io/AnyPS5/.

## Live site and independent checks

The user confirms the website is live with the RecompileX branding and first
gameplay milestone. This is user-confirmed evidence. A read-only check of the
homepage, converter, progress, history and input-mapper routes was attempted
from the current Cloud task, but each outbound request was denied by the
managed network. No independent HTTP response is claimed here. The live
upstream converter remains at https://boykopovar.github.io/AnyPS5/.

The Preview 4 source adds a PRAGMATA native-conversion milestone and separates
conversion, packaging, installation, library recognition, entry/startup,
graphics, audio, controller, gameplay and save/load status for all three
tested titles. It uses existing Dreaming Sarah screenshots; no PRAGMATA image
was available, so the site does not fabricate one. The site text says that
PRAGMATA's library loads and its guest reaches entry, then startup stops at an
unresolved branch. It does not call the game playable. The site's new
responsive statistics describe separately reported translation and recovery
measurements, not a single combined timing. The source change has not been
deployed; Pages remains manual-only and no deployment was started. The
website regression checks validate local paths, responsive breakpoints and
project claims, but they do not render the current source in desktop or mobile
browsers. The local preview was unavailable through this Cloud task, and no
Pages deployment was authorized. The
authenticated GitHub API now shows the user-created Preview 4 draft with the
requested title/tag and source target. Its body is empty. One asset,
`RxProbe-CURRENT-unsigned.ipa` (29,046,299 bytes), is attached; GitHub reports
digest
`sha256:2ea4b03745aa57b22294eaa36d06e1e1efc28b1effffa7ff98c7caa236dd561a`.
The available API reader cannot download binary release assets, so its
contents and build provenance remain unverified. The release notes, matching
empty player, manifest and checksum file still need completion. The homepage
download link remains the existing Releases page rather than claiming Preview
4 is published.

RecompileX Pages deployment remains manual-only and requires the checkbox on
each run. Do not dispatch or redeploy as part of routine development. If the
user later requests a deployment, use **Actions → Pages → Run workflow**,
select `main`, and check **Include the RecompileX homepage and keep the
converter under /converter/**. The local preflight above validates assembly
without upload or deployment; it does not replace the hosted Pages steps.

The requested GitHub repository description is:

> Native PS5-to-ARM64 game recompilation for iOS. Convert games entirely on your iPhone, resume interrupted conversions, and play supported titles natively through RecompileX and LiveContainer. No game uploads or cloud compilation required.

The README uses this exact wording, but the latest authenticated GitHub API
repository read still returns the prior description: “An experimental native
PS5-to-ARM64 game recompilation project targeting iOS, with demonstrated
gameplay through LiveContainer and the goal of fully offline, on-device
recompilation.” The connected GitHub tools expose no repository-description
update operation. The browser settings page is signed out and shows GitHub's
404 view, so the About field cannot be updated from this task. An authorized
repository administrator can paste the requested text into **Settings →
General → Description**. Update it before the public release announcement.
