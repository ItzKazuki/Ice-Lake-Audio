# Ice Lake SOF firmware

`sof-icl.ri` is the Sound Open Firmware binary for the Ice Lake DSP.

- Source: `thesofproject/sof-bin`, branch `main`,
  `v2.2.x/sof-v2.2/intel-signed/sof-icl.ri`
- Version string embedded in the binary: `57864`
- SHA-256:
  `ba5b9271d8266a09ceef17582bc3de7d690d788e87a4df690055ce4eaf37b2ed`
- License: BSD-3-Clause; see the repository-level `LICENSE.sof`.

This is a scaffold asset for the Ice Lake target. It must be re-validated
against the firmware version reported by Linux on the actual machine, and
matched with the topology used there (`sof-icl-es8336-ssp0.tplg`).
