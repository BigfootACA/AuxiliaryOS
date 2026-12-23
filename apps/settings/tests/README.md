# XML settings selftest

The fixture runner should load `xml-selftest.js` in the settings apphost and
call `settingsXmlSelftest.run()`.

The checks cover the native snapshot shape, the preference write path, range
validation, and the rule that PIN hashes and Wi-Fi passphrases never enter the
script model. The test is written but not run in this branch.
