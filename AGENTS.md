# Native Sonos workstream

Before changing backend integration, read
[the architecture and implementation tracker](docs/native-sonos-plan.md).
Update its phase status, remaining work and concrete evidence in the same commit
as each implementation change. Planning complete does not mean implemented;
untested hardware behaviour must remain explicitly unverified.

Preserve all existing Music Assistant, parent/child UI, volume, artwork,
configuration and signed-update behaviour. Regressions block phase completion;
do not weaken existing tests or safety checks to accommodate the native backend.
Use the tracker's focused/full validation gates and record actual results.
