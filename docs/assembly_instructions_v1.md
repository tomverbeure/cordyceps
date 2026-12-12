
# Assembly Instructions

## Do Not Populate

The v1 PCB contains a bunch of components that don't need to be populated. They were 
only added for initial bringup and debug reasons. 

* SDcard support not implemented: J8 and surrounding resistors and capacitor.

  I didn't implement SDcard support in the firmware and currently don't plan to do 
  so. If it ever comes to it, these can always be added later.

* RP2350B single wire debug: J7

  I always load new firmware over USB and haven't needed to use GDB on the RP2350B.

* Ethernet SNI connector: J2

  This connector was added to connect a logic analyzer, just in case. However,
  there's a metal piece that sits in the way when the board is plugged into the scope,
  so this connector is useless.

* BDM connector: J5

  This connector was a backup plan in case the RP2350B wouldn't be able to control the
  BDM interface for some reason. But it everything worked fine, so not needed.

## Assembly Sequence

**Getting the RP2350B up and running**

The board is nothing when the RP2350B doesn't work, so let's get that up and running first.

* USB-C connector J7

  I start with that and then check to make sure there are no shorts between any of the pins.

* R3, R4

* Core2350B

  Use pinheaders to solder the Core2350B module to the PCB. Ideally use
  2 10x2 and 2 6x2 headers, but you can also make it work with 4 10x1 and
  4 6x1 headers..

  Be careful when soldering the contacts close to the flex cable connector
  on the module board. I wasn't and shorted some of the tiny pins of that
  connector. The only way to get rid of the shorts was to desolder the connector
  with hot air.

  ![Core2350B flex connector](core2350b_flex_connector.jpg)

* The `3V3_EN` circuit: all components that surround Q1 and Q2

  You do NOT need to do anything with JP7 and JP8. These are jumpers with a solder
  bridge that is closed by default, as it should be.

  The goal of this circuit is to make `3V3_EN` high only when 5V power is present,
  either through USB VBUS or the 5V on the 100-pin connector, and when there is
  3V3 present on the 100-pin connector.

  What we want to avoid here is that the RP2350B powers up and drive any pin of the
  100-pin connector when the oscilloscope 3V3 rail isn't powered on yet. This might
  result in latchup inside the scope.

  However, this makes it impossible to power up the RP2350B when the board is not
  plugged into the scope but connect to USB, for testing. 

  The ugly solution is to temporarily add a patch wire and resistor from jumper
  JP7 to the top of resistor R9:

  ![3V3_EN patch](3V3_EN_resistor.png)

  With this patch, RP2350B will be enabled when you connect the USB cable. It's
  a good thing to test before you solder the remaining components, but
  you should not forget to remove it when you plug in the PCB into the oscilloscope!

* SW1 (nBOOTSEL) and SW2 (RUN)

Now is a good time to check if there's a short between VBUS and GND, since this is
something that could potentially kill the USB port of your PC. If that comes
out clean.

With the `3V3_EN` patch installed, the RP2350B should power up successfully by
connecting the board to your PC with a USB-C cable. Press the nBOOTSEL button
and keep it pressed, then shortly press the RUN switch.


## Standalone booting the RP2350B 




The Waveshare Core2350B has a Raspberry Pi RP2350B chip on it.


Some important notes:
By default, the RP2350B will not boot when the PCB is not inserted in the scope. This is deliberate (see comment in the schematic.) This is definitely annoying because it means you can't test the PCB stand-alone. I solved that by soldering a wire from JP7 to the top of R9.  If you do that, the RP2350B will boot up fine when plugged into a USB-C port. IMPORTANT: YOU HAVE TO REMOVE THIS WIRE WHEN YOU PLUG IN THE PCB! For extra safety, add a 100k resistor between JP7 -> 100k -> patch wire -> top of R9. This way, you don't burn down the scope if you forget to remove the patch wire when the scope is plugged in. But still remove the patch wire to avoid latchup in the scope.
R5, R6, R7 are there in case I missconnected RXD/TXD etc. They were fine, so you need to solder 6 0 Ohm resistors that connect RXD to RXD_FINAL etc. 
JP7 and JP8 don't need to be populated: they were only there for bringup testing. But if you decided to populate them, make sure to first kill the connection with an exacto knife.

Use pin headers to solder the Core2350B module to the PCB.
If U1 is too much hassle to solder and you don't want the non-existent SDcard support, you can solder wires from the Core2350B module pins to the holes for J5, so that BDM_FRZ_RP is connected straight to BDM_FRZ_SW/BDM_FRZ (and similar for DSCK, DSDI and DSDO.)
The PCB has TOP and BOTTOM labels: these indicate how to insert the PCB into the scope, it doesn't indicate the component side of the PCB. I've plugged in the board the wrong way a couple of times: it didn't kill the scope or the PCB, but I don't recommend that you try it. :-)
I'd use the following sequence:
Solder the USB-C connector. Check for shorts.
Solder R3, R4
Solder the components surrounding Q1 and Q2.
Solder the Core2350B. Be sure not to accidentally short the pins on the tiny flex cable connector on the Core2350B. I did, and the only solution was to hot-air remove that connector.
Solder the 100k resistor and patch wire from JP7 to the top of R9.
Solder SW1 and SW2.
Plug in the USB-C cable while pressing BOOTSEL (SW1)
The Core2350B should show up as a USB drive on your PC.
Drag the UF2 firmware file to the drive. This programs the Core2350B. It will reboot.
There should now be 2 USB serial ports on your PC. They will show up as COM ports. (I have only tried this on a Mac so far.) Use Putty to connect to both of them, baud rate doesn't matter. 
In one of them, type "help" (don't use backspace if you mistype, it won't be help, just retry.) It should print a bunch of commands. That COM port is the debug console. The other COM port is the SCPI serial port USB tunnel. It won't do anything if the PCB is not inserted into the scope.
The Core2350B is working!
REMOVE THE PATCH WIRE!!!
Solder the RTC related components
Connect to the debug console again, do "rtc_debug on" and see some values passing by. It will indicate that the RTC hasn't been initialized yet and that VL=1 (voltage low). This means that the voltage was low at some point, not that the current voltage is low.
Do "rtc_debug off", "rtc_init 26:11:30-12:54:00". This programs the RTC. if you do "rtc_debug on", you'll see the current date/time and VL=0.
REMOVE THE PATCH WIRE!
Solder the remaining components INCLUDING R11. (In future firmware, this won't be needed anymore, but it won't do harm.)
Plug into the scope.
If all went well, you should see that it detected a TDS3VM communication module.
Under Utilities -> System I/O -> RS-232, you should see a baud rate of 3125000.
You should also see boot diagnostics from the scope on the debug console.
Connect to the other COM port with putty. Type "*IDN?". It should return a string like this: TEKTRONIX,TDS 3064B,0,CF:91.1CT FV:v3.41 TDS3VM:v1.00 TDS3FFT:v1.00 TDS3TRG:v1.00

Congratulations, it works!
