# Automated NotoSerifCJKtc VLW build

This repository workflow builds a Processing-compatible VLW directly from
`NotoSerifCJKtc-Regular.otf`. No local Processing installation is required.

The GitHub Actions workflow runs when the OTF or generator changes. It creates
`NotoSerifCJKtc_16_GB2312.vlw`, reloads it with Processing's PFont reader,
checks the serialized glyph-record count, and publishes both the VLW and report
as a workflow artifact.

The requested set is generated from valid GB2312 double-byte sequences plus
printable ASCII. The output is a bitmap font at 16 px. Successful serialization
and reload do not prove every requested code point has a real outline in the
source OTF; visual/coverage auditing remains a separate step.
