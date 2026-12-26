<!-- mainstream change notice: this file replaces NVIDIA's upstream SECURITY.md,
     which is kept verbatim as SECURITY.nvidia.md. See patches/0007-security-policy.md. -->
# Security

mainstream is a community fork of NVIDIA's Apache-2.0 DeepStream sources. It is
not an NVIDIA product, and NVIDIA's security team does not handle reports about it.

## Reporting a security issue in mainstream

Open a GitHub issue in this repository with the **Security report** template:
<https://github.com/grimen/mainstream/issues/new?template=security_report.md>

Please include:

- the mainstream commit or release, and the GPU, driver and ROCm version
- what kind of issue it is (code execution, memory corruption, denial of service, ...)
- steps to reproduce it, and a proof of concept if you have one
- what an attacker could do with it

Issues are public. Leave out exploit code that would put current users at risk;
say in the issue that you have it, and the maintainer will ask for it privately.

## Issues in NVIDIA's own code or products

A problem that also exists in NVIDIA's DeepStream release, drivers or closed
libraries belongs to NVIDIA. Report it to NVIDIA as described in
[SECURITY.nvidia.md](SECURITY.nvidia.md).
