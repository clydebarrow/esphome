from tests.testing_helpers import ComponentManifestOverride


def override_manifest(manifest: ComponentManifestOverride) -> None:
    # Only the command parser is tested, which needs neither Wi-Fi nor the component itself
    manifest.config_schema = None
    manifest.dependencies = []
    manifest.auto_load = []
    manifest.resources = [
        resource
        for resource in manifest.resources
        if not resource.resource.startswith("receiver_identity.")
    ]
