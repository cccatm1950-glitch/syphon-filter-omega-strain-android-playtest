# Android APK updates and app data

The Android application keeps a stable application ID:

`com.syphonfilter.omegastrain`

The Gradle build now takes its `versionCode` from GitHub Actions' monotonically increasing `GITHUB_RUN_NUMBER`. Android can therefore identify each later build as a newer version.

## Persistent signing is required

Android only permits an APK to update an installed app when both APKs are signed with the same certificate. A fresh GitHub-hosted runner can generate a different default debug key, so the default debug signature is not suitable for reliable updates between CI runs.

Configure these four **GitHub Actions repository secrets** before relying on in-place updates:

- `ANDROID_KEYSTORE_BASE64`: the base64-encoded contents of a persistent JKS or PKCS12 keystore.
- `ANDROID_KEYSTORE_PASSWORD`: the keystore password.
- `ANDROID_KEY_ALIAS`: the alias of the signing key in that keystore.
- `ANDROID_KEY_PASSWORD`: the signing key password.

Create the keystore once, keep a secure backup, and never rotate or replace it for routine APK builds. Do not commit the keystore or its passwords to the repository. Once the secrets are configured, the workflow signs debug APKs with that same key. If the secrets are absent, builds continue using Gradle's ordinary debug signing for development, but those APKs are not guaranteed to update one another.

## Existing installations

Builds made before persistent signing was configured may have been signed with temporary CI debug keys. A new persistent key will not match those signatures. Do not uninstall the currently installed app until its important files have been backed up and a migration plan is ready. The ISO and derived game data are stored under the app's external files directory; uninstalling can remove that directory.

A normal in-place update signed with the same key preserves the app's private and app-specific external files. It does not require moving or re-verifying the ISO.

## Versioning

The workflow run number is used as the Android `versionCode`, with a matching `0.1.<run-number>` version name. Do not reset the Actions run counter or lower the version code for a published test build.
