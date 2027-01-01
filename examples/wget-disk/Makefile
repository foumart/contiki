# The downloader of the web browser: writes disk images onto a floppy.
# Stand-alone, needs only cc65: make

wget.apple2enh: wget.c
	cl65 -t apple2enh -Oirs -o $@ $<

clean:
	rm -f wget.apple2enh wget.o
