AM_CFLAGS = $(VEEJAY_CFLAGS)

AM_CPPFLAGS = -I$(top_srcdir) -I$(includedir) \
              -I$(top_srcdir)/thirdparty \
              $(FFMPEG_CFLAGS) \
              $(XML2_CFLAGS)

SAMPLE_LIB_FILE = libsample.la

noinst_LTLIBRARIES = $(SAMPLE_LIB_FILE)

libsample_la_SOURCES = sampleadm.c vj-fx-transport.c

EXTRA_DIST = sampleadm.h vj-fx-transport.h