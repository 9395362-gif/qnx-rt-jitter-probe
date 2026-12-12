# QNX — Licence Step (William's step, ~10 min, his own browser)

The QNX SDP 8.0 download is behind a free myQNX account. No account was
created and nothing was paid — this step needs you.

## What to do

1. On your own device browser (phone or computer — NOT the cloud browser),
   open **https://www.qnx.com/getqnx**
2. If you don't have a myQNX account: click **"create a myQNX account"**,
   register with your email, verify it, then return to qnx.com/getqnx.
   If you already have one: click to sign in.
3. On the getqnx page as a signed-in user: **accept the non-commercial
   licence terms** and get the free licence.
4. In myQNX, **deploy** the licence to your account. Accepting alone is not
   enough — the installer checks that the licence is deployed.
5. Still in your myQNX account, download the **QNX Software Center installer
   for Linux Hosts** (about 104 MB, a file like
   `qnx-setup-2.0.4-202501021438-linux.run`) and send it to me, or tell me
   it's downloaded. I will run it and install SDP 8.0 from there.

## What NOT to do

- Don't use the cloud browser for the myQNX sign-up (datacenter IPs have
  caused account disables on other services before).
- Don't pay anything — the QNX Everywhere non-commercial licence is free.
- Don't download the 20 GB "Quick Start QEMU image" package — we build the
  image locally instead (~170 MB).

## After this step

Once the licence is deployed and I have the Software Center installer, I
install SDP 8.0 (~30 min, mostly download, ~6.4 GB), then build and boot a
QNX 8.0 image in QEMU. The entry itself ("QNX Real-Time Jitter Probe") is
built after Dec 6, once PriceCall is submitted.
