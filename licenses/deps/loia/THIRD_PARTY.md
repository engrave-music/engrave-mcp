# Third-Party Notices

`loia` incorporates and ports code from the following open-source libraries under permissive licenses:

## pugixml (1.15)

- **Used in**: `modules/loia.xml.cppm`, `src/xml.cpp` (`loia.xml` — pure C++23 module port of the core DOM, in-situ parser, encoding converter, and serializer; XPath, wchar mode, and STL/stdio adapters removed)
- **Upstream**: https://pugixml.org/ (https://github.com/zeux/pugixml, release `v1.15`)
- **License**: MIT License

```text
MIT License

Copyright (c) 2006-2025 Arseny Kapoulkine

Permission is hereby granted, free of charge, to any person
obtaining a copy of this software and associated documentation
files (the "Software"), to deal in the Software without
restriction, including without limitation the rights to use,
copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the
Software is furnished to do so, subject to the following
conditions:

The above copyright notice and this permission notice shall be
included in all copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND,
EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES
OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND
NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT
HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY,
WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR
OTHER DEALINGS IN THE SOFTWARE.

pugixml is based on the pugxml parser:
Copyright (C) 2003, by Kristen Wegner (kristen@tima.net)
```

## zmij

- **Used in**: `src/zmij.cpp` (`loia.text` shortest IEEE-754 float formatting)
- **License**: MIT License (Copyright (c) 2025 - present, Victor Zverovich)

## OffsetAllocator

- **Used in**: `src/offset_allocator.cpp`, `modules/loia.mem.cppm` (`loia::OffsetAllocator`)
- **License**: MIT License (Copyright (c) 2023 Sebastian Aaltonen)
