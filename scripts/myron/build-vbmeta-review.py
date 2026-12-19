#!/usr/bin/env python3
"""Rebuild local AVB metadata for review while preserving original flags and descriptors."""
import argparse
import importlib.util
import os
from pathlib import Path
import re
import tempfile


def load_avb(path):
    spec = importlib.util.spec_from_file_location("myron_avbtool", path)
    if not spec or not spec.loader:
        raise ValueError("Cannot load avbtool")
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--avbtool", required=True)
    parser.add_argument("--key", required=True)
    parser.add_argument("--original", required=True, type=Path)
    parser.add_argument("--replacement", action="append", required=True)
    parser.add_argument("--partition-size", action="append", default=[],
                        metavar="NAME=BYTES", help="pad standalone metadata to the partition size")
    parser.add_argument("--output", required=True, type=Path)
    args = parser.parse_args()
    avb = load_avb(args.avbtool)
    tool = avb.Avb()
    if args.output.exists():
        raise ValueError("Output directory already exists")
    sizes = {}
    for value in args.partition_size:
        name, sep, size = value.partition("=")
        if not sep or name not in ("vbmeta", "vbmeta_system") or name in sizes or not size.isdecimal() or int(size) <= 0:
            raise ValueError("Invalid partition size: " + value)
        sizes[name] = int(size)
    replacements = {}
    kinds = (avb.AvbHashDescriptor, avb.AvbHashtreeDescriptor)
    for entry in args.replacement:
        name, sep, path = entry.partition("=")
        if not sep or not re.fullmatch(r"[a-z0-9_]+", name) or name in replacements:
            raise ValueError("Invalid or duplicate replacement: " + entry)
        footer, _, descs, _ = tool._parse_image(avb.ImageHandler(path, read_only=True))
        matches = [d for d in descs if isinstance(d, kinds) and d.partition_name == name]
        if not footer or len(matches) != 1:
            raise ValueError("Expected one matching footer descriptor for " + name)
        # Verify the actual payload and hash tree against the descriptor.
        with tempfile.TemporaryDirectory() as verify_dir:
            os.symlink(Path(path).resolve(), Path(verify_dir) / (name + ".img"))
            if not matches[0].verify(verify_dir, ".img", {}, None, False):
                raise ValueError("Invalid replacement content: " + name)
        replacements[name] = matches[0]

    with avb.load_public_key(args.key) as key:
        public_key = key.encode()
    plans = []
    used = set()
    for name in ("vbmeta", "vbmeta_system"):
        image = avb.ImageHandler(str(args.original / (name + ".img")), read_only=True)
        footer, header, descriptors, _ = tool._parse_image(image)
        blob = tool._load_vbmeta_blob(image)
        if footer or header.algorithm_type == 0 or not avb.verify_vbmeta_signature(header, blob):
            raise ValueError("Expected signed standalone metadata: " + name)
        aux = avb.AvbVBMetaHeader.SIZE + header.authentication_data_block_size
        start = aux + header.public_key_offset
        if blob[start:start + header.public_key_size] != public_key:
            raise ValueError("Signing key does not match original " + name)
        if header.public_key_metadata_size:
            raise ValueError("Public key metadata cannot be preserved by this tool")
        if name == "vbmeta":
            chains = [d for d in descriptors if isinstance(d, avb.AvbChainPartitionDescriptor)
                      and d.partition_name == "vbmeta_system"]
            if len(chains) != 1 or chains[0].public_key != public_key:
                raise ValueError("System metadata key does not match the root chain")
        algorithm, _ = avb.lookup_algorithm_by_type(header.algorithm_type)
        changed = False
        result = []
        for desc in descriptors:
            partition = getattr(desc, "partition_name", None)
            if isinstance(desc, kinds) and partition in replacements:
                replacement = replacements[partition]
                if type(desc) is not type(replacement) or partition in used:
                    raise ValueError("Descriptor type or ownership conflict: " + partition)
                result.append(replacement)
                used.add(partition)
                changed = True
            else:
                result.append(desc)
        plans.append((name, header, algorithm, result, changed, sizes.get(name, image.image_size)))
    if used != set(replacements):
        raise ValueError("Replacement not found in parent metadata: " + repr(set(replacements) - used))

    args.output.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=args.output.parent) as tmp:
        stage = Path(tmp) / "review"
        stage.mkdir()
        for name, h, algorithm, descriptors, changed, partition_size in plans:
            if not changed:
                continue
            blob = tool._generate_vbmeta_blob(
                algorithm, args.key, None, descriptors, None, None,
                h.rollback_index, h.flags, h.rollback_index_location,
                None, None, None, None, None, None, None, None,
                h.release_string, None, h.required_libavb_version_minor)
            new_header = avb.AvbVBMetaHeader(blob[:avb.AvbVBMetaHeader.SIZE])
            if not avb.verify_vbmeta_signature(new_header, blob):
                raise ValueError("Generated signature failed")
            if len(blob) > partition_size:
                raise ValueError("Metadata exceeds original partition size: " + name)
            padded = blob + bytes(partition_size - len(blob))
            path = stage / (name + ".img")
            path.write_bytes(padded)
            _, _, actual, _ = tool._parse_image(avb.ImageHandler(str(path), read_only=True))
            if [d.encode() for d in actual] != [d.encode() for d in descriptors]:
                raise ValueError("Descriptor round trip failed for " + name)
        os.rename(stage, args.output)
    print("Review metadata written to", args.output)
    print("Original flags and rollback indices preserved. Device trust remains unverified.")


if __name__ == "__main__":
    main()
