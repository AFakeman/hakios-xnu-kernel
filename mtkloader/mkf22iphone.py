#!/usr/bin/env python3
"""
The iPhone X's names for f22loader.c's f22_ident=x, taken by name out of xnuloader/identity.h (which
xnuloader/mkidentity.py makes from D22AP's device tree, as for the X6826B's loader): the root's model, target-type
and compatible and /product's product-id, as byte arrays. Only these four, so that the loader stays small: the F22
Pro's boot_a has almost no room left. build_f22loader.sh runs it for the loader, userland/build_f22pro.sh for inject_location.c; the output is a build
file, not kept in git.

  mkf22iphone.py IDENTITY.H OUT.H
"""
import re
import sys

WANT = (("identity_root", "model", "iphone_model"), ("identity_root", "target-type", "iphone_target_type"),
        ("identity_root", "compatible", "iphone_compatible"), ("identity_product", "product-id", "iphone_product_id"))


def table(text, name):
    props = re.search(r"%s\[\] = \{(.*?)\};" % name, text, re.S).group(1)
    data = re.search(r"%s_data\[\] = \{(.*?)\};" % name, text, re.S).group(1)
    data = bytes(int(x, 0) for x in re.findall(r"0x[0-9a-fA-F]+|\b\d+\b", data))
    return {n: data[int(o):int(o) + int(l)] for n, o, l in re.findall(r'\{ *"([^"]+)", *(\d+), *(\d+) *\}', props)}


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    text = open(sys.argv[1]).read()
    out = ["/* Made by mtkloader/mkf22iphone.py from xnuloader/identity.h. */"]
    for tab, prop, var in WANT:
        value = table(text, tab).get(prop)
        if not value:
            sys.exit("mkf22iphone.py: no %s in %s of %s" % (prop, tab, sys.argv[1]))
        out.append("static const unsigned char %s[%d] = {%s};" % (var, len(value), ",".join("0x%02x" % b for b in value)))
    with open(sys.argv[2], "w") as f:
        f.write("\n".join(out) + "\n")


if __name__ == "__main__":
    main()
