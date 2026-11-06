.. _snippet-ctr-secure-boot-app:

Secure boot, application image (ctr-secure-boot-app)
####################################################

.. code-block:: console

   west build -- -D<app>_SNIPPET=ctr-secure-boot-app

Application-side counterpart of :ref:`snippet-ctr-secure-boot-mcuboot`.
``<app>`` is the sysbuild image name (the application directory, e.g. ``clime``).
