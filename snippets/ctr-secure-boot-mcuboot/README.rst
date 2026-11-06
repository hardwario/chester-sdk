.. _snippet-ctr-secure-boot-mcuboot:

Secure boot, MCUboot image (ctr-secure-boot-mcuboot)
####################################################

.. code-block:: console

   west build -- -Dmcuboot_SNIPPET=ctr-secure-boot-mcuboot \
                 -D<app>_SNIPPET=ctr-secure-boot-app \
                 -DSB_CONFIG_BOOT_SIGNATURE_KEY_FILE=\"/path/to/key.pem\"

Hardens the MCUboot image of the ``-sb`` variants: downgrade prevention,
AP-Protect lock and FPB disable. Use together with
:ref:`snippet-ctr-secure-boot-app`.

* A locked unit can only be recovered by a full erase, which wipes the UICR
  (serial number, claim token, BLE passkey). Back it up first.
* FOTA downgrades are rejected; ship a higher version instead.
