/* SPDX-License-Identifier: MIT; generic kernel-only identity, authored for this port. */
struct identity_prop { const char *name; unsigned offset, length; };
static const struct identity_prop identity_root[] = {{"model", 0, 12},{"compatible", 12, 9},{"device_type", 21, 8}};
static const unsigned char identity_root_data[] = {81,73,78,32,70,50,50,32,80,114,111,0,65,112,112,108,101,65,82,77,0,98,111,111,116,114,111,109,0};
static const struct identity_prop identity_product[] = {{"product-name", 0, 15}};
static const unsigned char identity_product_data[] = {72,97,107,105,79,83,32,70,50,50,32,80,114,111,0};
static const struct identity_prop identity_haptics[] = {{"haptics-supported", 0, 4}};
static const unsigned char identity_haptics_data[] = {0,0,0,0};
