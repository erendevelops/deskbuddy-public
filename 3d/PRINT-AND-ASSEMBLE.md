# CYD Dragon Desk Buddy · Revision 11

The black rear shell, wing frames, three dorsal spikes, horn collars, and all four paws are a single print. The black bezel and front frame are also a single print. Use the two matching Revision 11 enclosure pieces together. No same-color shell ornaments need assembly. The cream wings are two independent prints, one left and one right. Open Cream-wings-print-plate.3mf to print both on a single bed. There is no crossbar.

## Check fit first

Print `STL/Fit gauge/00-print-first-CYD-fit-gauge.stl`. Hold the CYD behind it with the display facing the aperture and the wider black LCD border on the **left**, as shown in the board photo. Align all four mounting holes and check that the LCD's metal frame rests clear of the step and that the window exposes the active pixels. The gauge holes are clearance holes for checking alignment. The production frame uses screw pilots.

The reference hole pitch is 78.4 × 42.0 mm. The mounting pattern is shifted 2.9 mm to the left within the shell to center the visible LCD aperture. Use the included fit gauge and the two matching Revision 11 enclosure pieces. The active screen reference is 60.0 × 44.4 mm and the printed aperture is 60.8 × 45.2 mm. The PCB seating plane is 43.2 mm from the outer rear face. The inner face of the fascia is 50.0 mm from the rear face and the LCD relief extends 48.55 mm from that face. The reference did not establish the glass-to-PCB stack height of the photographed board, so check clearance with the gauge. Use thin nonconductive washers at the mounting holes if needed to move the board slightly away from the face. If the glass contacts the gauge or the holes do not align, adjust the CAD before printing the case.

The core enclosure is 106 × 81 × 51.65 mm including the black bezel. With cosmetics the assembled width is about 150 mm. There are open side slots on both sides at the PCB height. Dry-fit your actual data cable before final assembly. The slot geometry allows access from either side without committing to an exact USB connector revision, and the rear shell is intentionally open at those notches. Optional flush inserts include a blank and a 12 × 7.4 mm pass-through. Dry-fit before using thin removable tape on the inside of the insert. Mirror the insert in your slicer if your cable uses the opposite side. Leave it out if your plug needs more clearance.

## Slice and print

Use the separate STLs. The 3MF is an assembled geometry reference and is not a sliced job or arranged print plate. Print each STL once, preserving the orientation in the file. Print the pod, keycaps, and fit gauge first if you'd like to test the switch and CYD fits together. The switch plate is angled in the assembly, and its STL is already turned with that plate on the print bed.

- Start with a 0.4 mm nozzle, 0.20 mm layers, 3 walls, 4 top/bottom layers and 15% infill. Try 0.16 mm for the horns, claws and keycaps. Use matte black or charcoal PLA for the shell and front bezel and warm ivory PLA for the separate accent parts.
- Keep the rear shell in its supplied back-down orientation. Its print footprint is about 152 × 95 mm before supports or brim. Use build-plate-only organic/tree supports under the wings, feet, and top ornaments where they start above the plate. Preview the sliced layers before printing. Keep supports out of the speaker holes, the cavity, the screw pilots, and the wing insert channels. The cream wing plate has two face-down objects. Start with supports off for this plate and check the short bridge behind each black rib in your slicer. Preserve the supplied orientation.
- Print the combined front panel face-down in its supplied orientation. Add local support only where the raised outer black rim needs it. Print the key pod and caps as supplied and the horns base-down. Check the short keycap stem bridges and the rear curves of the horn tips before enabling support on these smaller pieces.
- See [PRINT-SETTINGS.md](PRINT-SETTINGS.md) for slicer settings, where to paint supports, and how to remove them from the wing tips.
- Dry-fit the left and right cream wings before gluing. Clear support crumbs from the matching pockets and keep first-layer flare off the mating edges.

## Assemble

1. Fit the two 14 mm MX-style plate-mount switches (17.3 mm spacing) into the pod. Press the caps onto the stems by hand. If a printed socket is tight, clean it up gradually or use aftermarket caps that are no wider than 16.5 mm near the neighboring key. Standard 1U caps may collide at this spacing. Remove the pod from the screen before doing any fitting or soldering.
2. Feed the switch wires through the front panel. Attach the pod from behind with two M2 × 8 mm screws. Leave enough wire slack to remove it for service. The pod prints separately so you can load and replace the switches without reaching through the enclosure.
3. Seat the PCB against the four posts from the back and fasten gently with M2.5 × 5 mm screws, subject to the gauge fit. Use an insulating washer if a screw head is close to a component. Seat the front on the rear shell and secure it with four M3 × 10 mm countersunk screws through the visible front holes. Open the printed pilots with the appropriate drill or tap by hand if needed. Do not force the screws.
4. Dry-fit each cream wing from behind its matching black wing frame. Its small bridge sits behind the black rib. Apply a small dot of gel CA to the pocket and seat the cream wing from the rear. Repeat on the other side. Use the matching Revision 11 shell.
5. Dry-fit the two cream horns and the cream claw strips. Apply a small amount of gel CA to those color inserts if their dry fit needs retention. Keep adhesive clear of the seam around the screw-fastened front panel.


## Audio later

The rear shell has a central speaker grille and a separate 2.2 mm microphone port. The two optional, removable carriers attach to their posts with M2 × 4 mm screws. The speaker carrier has a 17 mm pass-through and strap slots. Use a foam gasket around the driver's outlet and secure its body with a narrow strap or foam tape, depending on its frame. Align the microphone's acoustic opening with the side of its carrier that faces the rear port and seal around it with foam. The mic bay and speaker carrier are generic. Measure the actual modules and the remaining clearance behind your board before fixing either in place, particularly if the module has a tall connector. The carriers can stay out until you add audio.

The eyes in the preview represent display artwork. The package contains case geometry only. All parts were checked digitally for a closed, connected mesh and assembled model overlaps. Physical fit and slicer behavior have yet to be tested.
