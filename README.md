# InputStream AC-4 (alpha)

A Kodi 21 "Omega" add-on that plays MPEG transport streams with AC-4 audio, the sound format of ATSC 3.0 (NextGen TV) stations in the US. Kodi itself needs no changes.

The add-on reads the stream, decodes the AC-4 audio, and gives Kodi the sound as PCM. The video is passed on as it is, so Kodi still decodes it in hardware.

This is an alpha version to show that the approach works. It isn't an official Kodi add-on and isn't in the Kodi repository.

## What works

Tested with Kodi 21.3 on 64-bit Windows 11, with an HDHomeRun Flex 4K and other ATSC 3.0 tuners:

- Live channels with HEVC video and stereo or 5.1 AC-4
- Recordings in .ts files, with seeking and pause
- Other audio tracks in the stream, such as AC-3, are passed to Kodi

## What doesn't work yet

- There are only builds for 64-bit Windows.
- Live channels can't be paused or rewound.
- 5.1.4 and 7.1.4 sound is mixed down to 5.1.
- Encrypted (DRM) channels don't play, and there are no plans for that.
- Subtitles aren't passed on.
- The decoder doesn't support object audio (A-JOC), IMS, or some rarer AC-4 features. The [FFmpeg pull request](https://code.ffmpeg.org/FFmpeg/FFmpeg/pulls/26821) has the full list.
- Kodi shows the sound as PCM, not as AC-4.

## Try it

1. Get the zip from [Releases](https://github.com/ferrellsl/inputstream.ac4/releases).
2. In Kodi, turn on **Settings > System > Add-ons > Unknown sources**, then use **Add-ons > Install from zip file**.
3. The add-on only plays streams that ask for it. The simplest way is a text file named `test.strm` with these two lines, opened from Kodi's **Videos > Files**:

```
#KODIPROP:inputstream=inputstream.ac4
http://<tuner address>:5004/auto/v<channel>
```

The second line can also be the path of a .ts file.

For a channel list, use the [IPTV Simple Client](https://github.com/kodi-pvr/pvr.iptvsimple) add-on with an M3U playlist that has the same property:

```
#EXTM3U
#EXTINF:-1 tvg-chno="108.1",KAET
#KODIPROP:inputstream=inputstream.ac4
http://<tuner address>:5004/auto/v108.1
```

## Build it

You need Visual Studio 2022 with C++, CMake, Git, and [MSYS2](https://www.msys2.org) with `make`. Then run:

```powershell
powershell -ExecutionPolicy Bypass -File build.ps1
```

The script gets FFmpeg and Kodi's add-on headers, applies the patches in `ffmpeg/`, and puts the zip in `dist/`.

## How it's made

- `src/Main.cpp` is the whole add-on. It uses Kodi's inputstream interface and does its own demuxing.
- `ffmpeg/0001` and `0002` are the AC-4 decoder, the same code as in the FFmpeg pull request. It's based on the decoder that Paul B Mahol wrote in 2019.
- `ffmpeg/0003` finds AC-4 tracks that a tuner has left unlabeled.

FFmpeg is linked into the add-on, with only the parts that it needs. It doesn't touch the FFmpeg that Kodi uses.

If Kodi's player gets support for audio decoder add-ons, the same decoder could move there, and this add-on wouldn't have to do the demuxing.

## License

The add-on is licensed under GPL-2.0-or-later, like Kodi's add-on headers. The FFmpeg patches are LGPL-2.1-or-later, like FFmpeg.

Dolby and AC-4 are trademarks of Dolby Laboratories. This project isn't connected with Dolby or the Kodi Foundation.
