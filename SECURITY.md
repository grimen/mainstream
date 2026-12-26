<!-- mainstream change notice: this file replaces NVIDIA's upstream SECURITY.md,
     which is kept verbatim as SECURITY.nvidia.md. See patches/0007-security-policy.md. -->
# Security

mainstream is a community fork of NVIDIA's Apache-2.0 DeepStream sources. It is
not an NVIDIA product, and NVIDIA's security team does not handle reports about it.

## Reporting a security issue in mainstream

Report it privately through GitHub. Please do not open a public issue:
<https://github.com/grimen/mainstream/security/advisories/new>

Please include:

- the mainstream commit or release, and the GPU, driver and ROCm version
- what kind of issue it is (code execution, memory corruption, denial of service, ...)
- steps to reproduce it, and a proof of concept if you have one
- what an attacker could do with it

Only you and the maintainer can see the report until it is published. The
maintainer replies there, and publishes an advisory once a fix is available.

## Issues in NVIDIA's own code or products

A problem that also exists in NVIDIA's DeepStream release, drivers or closed
libraries belongs to NVIDIA. Report it to NVIDIA as described in
[SECURITY.nvidia.md](SECURITY.nvidia.md).
