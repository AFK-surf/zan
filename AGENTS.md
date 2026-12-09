# Zan

Run before every PR:
- `bash ui/scripts/check-pr-budget.sh`
- `bash ui/scripts/verify-native-ui.sh`

Irreducible rules (not mechanically checkable locally):
- **Git**: Single commit authored/committed as `Peng Xiao <pengxiao@outlook.com>`; merge via `gh pr merge --rebase` (never `--squash`, never `HEAD:`, never force-push `main` or move `v*` tags).
- **Clean-room & releases**: Never copy code from Kaze or restrictive browsers. Batch C++ changes into one GCP Windows build (destroy VM + disk after); never publish live releases or R2 `latest.json` without explicit owner approval.
- **Review**: 1 domain per PR; freeze & split (`CIRCUIT_BREAK`) on 2 consecutive P1 rounds in the same subsystem or any P0/P1 after R4; label evidence `Real Chromium <ver>` vs `Mock host`.
