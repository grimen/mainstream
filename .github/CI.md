# CI Switch

CPU CI always runs, on GitHub-hosted runners, for every pull request and every
push to `main`. To pause it, disable the workflow:

```sh
gh workflow disable cpu-ci.yml --repo grimen/mainstream  # pause
gh workflow enable cpu-ci.yml --repo grimen/mainstream   # resume
```

The AMD GPU workflow and the manual detector metadata comparison run only when
the Actions repository variable `MAINSTREAM_CI_ENABLED` is `true`. Any other
value, including an unset variable, skips their jobs. The AMD jobs also need a
registered self-hosted runner; without one they stay queued.

```sh
gh variable set MAINSTREAM_CI_ENABLED --repo grimen/mainstream --body true   # resume
gh variable set MAINSTREAM_CI_ENABLED --repo grimen/mainstream --body false  # pause
```

CPU CI cancels older runs for the same pull request or branch. AMD hardware runs
remain serialized and are never cancelled by a newer run.
