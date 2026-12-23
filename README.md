# Canon imagePROGRAF iPF760 — Unofficial macOS Driver (Apple SIlicon) 

## Purpose and Project Intent

This project is an independently developed, unofficial, native arm64 macOS CUPS driver for the Canon imagePROGRAF iPF760 large-format printer, with a Free Layout companion app.

It exists to restore compatibility between modern operating systems and otherwise functional hardware for which the original equipment manufacturer (OEM), Canon, no longer provides contemporary macOS driver support.

The project's objectives are interoperability, hardware preservation, and the extension of the useful operational life of existing equipment, avoiding unnecessary technological obsolescence and electronic waste. 

NB: The code itself is heavily AI-generated.

It is presented AS-IS and without any warranty or support.

**No copyright, patent, trademark or other intellectual property infringement is intended.**

## Build and install

```
make -C driver
sudo make -C driver install
lpadmin -p iPF760 -E -v ipf760://<printer-ip> -P /Library/Printers/PPDs/Contents/Resources/CN760N.ppd
make -C freelayout && make -C freelayout install
```

## How it prints

```
app -> PDF -> ipf760pdftopdl -> cgpdftoraster -> rastertoipf760 -> backend -> printer
```

`rastertoipf760` writes a CPCA job envelope around GARO (PJL header + HP-RTL style RGB raster, PackBits).
The printer does its own ink separation.

Written for interoperability. The colour tables and PPD under `driver/` are derived from data in Canon's
own driver, published for interoperability under Article 6 of Directive 2009/24/EC.

| Part | Folder |
|---|---|
| CUPS filters, backend (LPD on TCP 515), PPD, colour tables | `driver/` |
| Free Layout pre-filter, login agent, SwiftUI app | `freelayout/`, `driver/src/ipf760freelayout.c` |

## Development Methodology

The driver has been developed primarily through black-box reverse engineering, including:

- Passive observation and capture of communications between the original driver and printer (*on-the-wire analysis*).
- Experimental testing of printer commands, responses and protocol behaviour.
- Independent implementation of the interfaces necessary for interoperability.
- Limited and targeted decompilation solely to address gaps in knowledge that could not reasonably be resolved through observation, testing or readily available documentation.

Decompilation has been undertaken only to the extent considered necessary to achieve interoperability, rather than to directly reproduce Canon's proprietary software or its protected expression.

## Legal Basis for Interoperability

Development of this driver relies, insofar as applicable, upon the statutory provisions permitting software observation, analysis and reverse engineering for interoperability, including:

### European Union

[Directive 2009/24/EC on the legal protection of computer programs](https://eur-lex.europa.eu/eli/dir/2009/24/oj/eng):

- **Article 5(3)** — Permits lawful users to observe, study and test software during authorised use to determine its underlying ideas and principles.
- **Article 6** — Permits necessary and proportionate decompilation to establish interoperability with independently developed software, subject to the conditions specified therein.
- **Article 8(2)** — Renders contractual provisions contrary to these statutory exceptions void.

### United Kingdom

[Copyright, Designs and Patents Act 1988 (CDPA)](https://www.legislation.gov.uk/ukpga/1988/48/contents):

- **Section 50B** — Permits qualifying decompilation for the purpose of achieving interoperability.
- **Section 50BA** — Permits lawful observation, study and testing of computer programs.
- **Sections 50B(4) and 296A** — Invalidate contractual restrictions to the extent that they prohibit activities permitted by the relevant statutory exceptions.

The absence of readily available interface specifications and the discontinuation of contemporary OEM driver support provide relevant context for the necessity of this work.

Information obtained through decompilation is intended to be used exclusively for the permitted objective of interoperability, subject to the applicable statutory limitations.

## Independence and Intellectual Property

This project is not affiliated with, authorised, sponsored, endorsed or maintained by Canon Inc. or any of its subsidiaries.

It is intended as an independent implementation of the functionality necessary to communicate with existing Canon hardware, not as a reproduction or redistribution of Canon's proprietary driver software.

The Canon and imagePROGRAF names, together with the iPF760 model designation, are used solely to identify the hardware with which this software is intended to interoperate. All applicable trademarks and intellectual property rights remain with their respective owners.

**The purpose of this project is to keep existing hardware operational, not to appropriate the intellectual property of its manufacturer.**
