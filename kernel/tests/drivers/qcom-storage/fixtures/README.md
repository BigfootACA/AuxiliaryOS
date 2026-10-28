# Qualcomm storage device-tree fixtures

Each wrapper includes the real SoC DTSI from the Linux source tree passed to
`run.sh dt`; it does not duplicate or rewrite that source.  The wrappers only
supply labels that a board DTS normally provides:

- `clocks-provider.dtsi`: crystal and sleep clock inputs.
- `pmic-provider.dtsi`: PMIC rails referenced by the MSM8998 DTSI.

`sm8950.dts` and `sm8975.dts` use the posted Maili and Hawi DTSIs.  They are
extracted into the output directory, never into the reference tree.  The
posted DTSIs depend on the Hawi GPUCC and CAMCC binding headers, IPCC client
ID headers, and the Maili IPCC client ID header.  `run.sh --posted-repo`
records and extracts all of them from the immutable message commits.

| Wrapper | Included DTSI | Source |
| --- | --- | --- |
| `msm8916.dts` | `msm8916.dtsi` | Linux |
| `sdm660.dts` | `sdm660.dtsi` | Linux |
| `msm8998.dts` | `msm8998.dtsi` | Linux |
| `sdm845.dts` | `sdm845.dtsi` | Linux |
| `sm8150.dts` | `sm8150.dtsi` | Linux |
| `sm8250.dts` | `sm8250.dtsi` | Linux |
| `sm8350.dts` | `sm8350.dtsi` | Linux |
| `sm8450.dts` | `sm8450.dtsi` | Linux |
| `sm8550.dts` | `sm8550.dtsi` | Linux |
| `sm8650.dts` | `sm8650.dtsi` | Linux |
| `sm8750.dts` | `sm8750.dtsi` | Linux |
| `sm8850.dts` | `kaanapali.dtsi` | Linux |
| `sm8950.dts` | `maili.dtsi` | posted |
| `sm8975.dts` | `hawi.dtsi` | posted |
| `sc8180x.dts` | `sc8180x.dtsi` | Linux |
| `sc8280xp.dts` | `sc8280xp.dtsi` | Linux |
| `sc8380xp.dts` | `hamoa.dtsi` | Linux |
| `sc8480xp.dts` | `glymur.dtsi` | Linux |
| `qcs6490.dts` | `kodiak.dtsi` | Linux |
| `qcs6690.dts` | `milos.dtsi` | Linux |

The expected topology for the initial strict check is two UFS hosts on
SC8280XP, two SDHCI instances on Hamoa, and no storage controller nodes on
Glymur.  Absence is reported as `ND`; a disabled node is counted but is not a
probeable instance.

Posted sources:

- Maili DTSI: commit `87f52ce022d04198695a44d061ba2cec3b984260`,
  Message-ID `20261012-maili-dts-v3-3-8b499e7b9a52@oss.qualcomm.com`.
- Hawi DTSI: commit `18a4ac4158ea2886b0558eec5c29877146e100bd`,
  Message-ID `20260923-hawi-dt-post-v1-3-e41473b6298b@oss.qualcomm.com`.
- Maili IPCC: commit `7bdfabfc4a53e6157adefdc6f90b3f18228d8a93`.
- Hawi IPCC: commit `a6461f0b9b4285112425bb3070998398bf04ee08`.
- Hawi GPUCC: commit `9848d9df725e604a3901566eb3bf4e9cf4b93821`.
- Hawi CAMCC: commit `591cc634e981b26b8ae734628da1d76eb0433eb6`.

The provider nodes model only the fact that a board supplies these clocks and
rails.  They do not assert regulator voltage, clock rate, or power sequence
behaviour on hardware.
