# Mainstream website

The website is a static, dependency-free site in this directory. `.nojekyll`
disables Jekyll processing. `build_parity.py` regenerates the parity table in
`index.html` from a parity report (`just parity` writes `build/parity.json`) and
refreshes tracked reference links. Without a report it writes a placeholder, so the
committed page never carries a stale result.

Run locally from the repository root:

```sh
python3 site/build_parity.py                             # placeholder
python3 site/build_parity.py --report build/parity.json  # from a run
python3 -m http.server --directory site 8000
```

The second command starts a local preview at `http://localhost:8000`; it does not
publish the website.

## CI and publication

`.github/workflows/pages.yml` validates generated-content freshness, HTML structure,
unique IDs, and local assets, and uploads a private Actions artifact for relevant `main` changes and manual
runs. Its deployment job has a `!github.event.repository.private` guard, so it is
skipped while the repository is private. Adding or merging this workflow does not
enable GitHub Pages or make the site live.

When public visibility is intended:

1. Make the repository public through the normal go-public decision process.
2. In repository settings, open **Pages** and select **GitHub Actions** as the source.
3. Run the **Pages** workflow manually with **Run workflow**, or push a relevant
   change to `main`.
4. Confirm the `github-pages` deployment and the URL reported by the deploy step.
   The default URL is `https://grimen.github.io/mainstream/`.

Do not enable Pages or configure a public custom domain before the repository is
intended to be public. No DNS or custom-domain setup is required for the default
GitHub Pages URL.
