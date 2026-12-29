/*
	The IOP modules the port needs, from ps2sdk (Academic Free License 2.0). They are part of the ELF,
	so nothing has to be copied to the console next to it. The build passes ps2sdk's iop/irx folder
	as an include directory.
*/

	.section .rodata

	.macro IRX name, file
	.balign	16
	.globl	\name
\name:
	.incbin	"\file"
	.balign	16
	.globl	\name\()_end
\name\()_end:
	.endm

	IRX	irx_iomanX,		"iomanX.irx"
	IRX	irx_fileXio,	"fileXio.irx"
	IRX	irx_sio2man,	"sio2man.irx"
	IRX	irx_padman,		"padman.irx"
	IRX	irx_mcman,		"mcman.irx"
	IRX	irx_mcserv,		"mcserv.irx"
	IRX	irx_usbd,		"usbd.irx"
	IRX	irx_bdm,		"bdm.irx"
	IRX	irx_bdmfs,		"bdmfs_fatfs.irx"
	IRX	irx_usbmass,	"usbmass_bd.irx"
	IRX	irx_mx4sio,		"mx4sio_bd.irx"
	IRX	irx_libsd,		"libsd.irx"
	IRX	irx_audsrv,		"audsrv.irx"

	.section .note.GNU-stack,"",@progbits
