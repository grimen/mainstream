# CI Switch

All repository workflows run jobs only when the Actions repository variable
`MAINSTREAM_CI_ENABLED` is `true`. Any other value, including an unset variable,
skips the jobs without starting a runner.

```sh
gh variable set MAINSTREAM_CI_ENABLED --body true   # resume
gh variable set MAINSTREAM_CI_ENABLED --body false  # pause
```

CPU CI cancels older runs for the same pull request or branch. AMD and NVIDIA
hardware runs remain serialized and are never cancelled by a newer run.
