# 0007 — security policy for mainstream

Upstream SECURITY.md (NVIDIA PSIRT contacts) preserved verbatim at
SECURITY.nvidia.md. Root SECURITY.md now says that mainstream security issues
are reported privately through GitHub's private vulnerability reporting, and that
issues in NVIDIA's own code still go to NVIDIA. The issue template chooser's
security links (.github/ISSUE_TEMPLATE/config.yml) point at the private report form
and, for NVIDIA issues, at the NVIDIA copy.
CODE_OF_CONDUCT.md: the Enforcement section sends complaints to GitHub issues
instead of GitHub_Conduct@nvidia.com (the confidentiality sentence is dropped,
since issues are public).
Owner: A8. Reason: the repository goes public; reports about the fork must reach its maintainer, not NVIDIA.
Regenerate diff: `diff -u SECURITY.nvidia.md SECURITY.md`
