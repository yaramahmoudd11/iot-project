import getpass, hashlib

user = input("Username: ").strip().lower()
password = getpass.getpass("Password: ")
if len(password) < 16:
    print("Warning: a short password can be guessed from the public hash.")
password = user + "\n" + password
for label, salt in (("LOGIN_HASH (auth.js)", b"sitewatch-login"),
                    ("SIGNING_KEY (alert_secret.h)", b"sitewatch-sign")):
    print(label, hashlib.pbkdf2_hmac("sha256", password.encode(), salt, 200000).hex())
