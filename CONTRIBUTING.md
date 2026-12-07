# Contributing

## Versions

The project uses [semantic versioning](https://semver.org). The version lives in `version.txt`,
which `CMakeLists.txt` reads, and is managed by
[release-please](https://github.com/googleapis/release-please) from
[Conventional Commit](https://www.conventionalcommits.org) messages. Do not edit `version.txt`,
`CHANGELOG.md` or the manifest by hand.

| Commit prefix | Effect (before 1.0.0) | Effect (from 1.0.0) |
|---|---|---|
| `fix:` | patch | patch |
| `feat:` | minor | minor |
| `feat!:` or a `BREAKING CHANGE:` footer | minor | major |
| `docs:`, `chore:`, `ci:`, `test:`, `refactor:` | none | none |

Squash-merge pull requests with a conventional title. After each merge to `main` a release pull
request collects the changes; merging it tags `vX.Y.Z` and publishes a GitHub release.

## CI

`.github/workflows/ci.yml` builds and tests on Linux (GCC), macOS (AppleClang) and Windows (MSVC)
with Qt 6.8.3 for every pull request and every push to `main`.
