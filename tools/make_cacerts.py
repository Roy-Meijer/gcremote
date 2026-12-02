#!/usr/bin/env python3
"""Make source/cacerts.h: the root certificates gcremote trusts for HTTPS (wget, update),
taken from a Mozilla CA bundle. More can be added on the card as .gcremote/cacert.pem.
usage: make_cacerts.py [bundle.pem] > source/cacerts.h"""
import base64, re, sys

ROOTS = [
    "ISRG Root X1", "ISRG Root X2",                                           # Let's Encrypt
    "USERTrust ECC Certification Authority", "USERTrust RSA Certification Authority",
    "Sectigo Public Server Authentication Root E46", "Sectigo Public Server Authentication Root R46",
    "DigiCert Global Root G2", "DigiCert Global Root G3",
    "GTS Root R1", "GTS Root R3", "GTS Root R4",                              # Google
    "Amazon Root CA 1", "Amazon Root CA 2", "Amazon Root CA 3", "Amazon Root CA 4",
    "Microsoft RSA Root Certificate Authority 2017", "Microsoft ECC Root Certificate Authority 2017",
]

bundle = open(sys.argv[1] if len(sys.argv) > 1 else "/etc/ssl/certs/ca-certificates.crt").read()
pems = re.findall(r"-----BEGIN CERTIFICATE-----(.*?)-----END CERTIFICATE-----", bundle, re.S)
ders = [base64.b64decode("".join(p.split())) for p in pems]


def has_cn(der, name):
    return name.encode() in der


out, names = [], []
for name in ROOTS:
    match = [d for d in ders if has_cn(d, name)]
    if not match:
        sys.exit("not in the bundle: " + name)
    out.append(min(match, key=len))
    names.append(name)

print("/* Root certificates for HTTPS, made by tools/make_cacerts.py from the Mozilla CA list. */")
for i, (d, n) in enumerate(zip(out, names)):
    print("/* %s */" % n)
    print("static const unsigned char ca_%d[%d] = {" % (i, len(d)))
    for k in range(0, len(d), 16):
        print("\t" + ", ".join("0x%02x" % b for b in d[k:k + 16]) + ",")
    print("};")
print("static const struct { const unsigned char *der; unsigned len; } ca_roots[] = {")
for i, d in enumerate(out):
    print("\t{ ca_%d, %d }," % (i, len(d)))
print("};")
