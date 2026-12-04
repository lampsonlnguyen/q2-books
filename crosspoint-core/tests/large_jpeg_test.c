// SPDX-License-Identifier: MIT
#include <stdio.h>
#include <stdlib.h>
#include <jpeglib.h>
extern int booksDecodeJpeg(const unsigned char*,size_t,unsigned char**,unsigned*,unsigned*);
extern int booksDecodeJpegRgb(const unsigned char*,size_t,unsigned char**,unsigned*,unsigned*);
extern int booksProbeJpegFile(const char*,unsigned*,unsigned*);
static int run(int progressive) {
  struct jpeg_compress_struct c;
  struct jpeg_error_mgr err;
  unsigned char *encoded=NULL, *decoded=NULL;
  unsigned long length=0;
  unsigned w=0,h=0;
  unsigned char row[2051*3]={0};
  c.err=jpeg_std_error(&err);
  jpeg_create_compress(&c);
  jpeg_mem_dest(&c,&encoded,&length);
  c.image_width=2051;c.image_height=1517;
  c.input_components=3;c.in_color_space=JCS_RGB;
  jpeg_set_defaults(&c);
  if(progressive)jpeg_simple_progression(&c);
  jpeg_start_compress(&c,TRUE);
  while(c.next_scanline<c.image_height) {
    JSAMPROW rows[]={row};
    jpeg_write_scanlines(&c,rows,1);
  }
  jpeg_finish_compress(&c);
  jpeg_destroy_compress(&c);
  int ok=booksDecodeJpeg(encoded,length,&decoded,&w,&h) &&
      w==1026 && h==759;
  free(decoded);decoded=NULL;
  ok=ok && booksDecodeJpegRgb(encoded,length,&decoded,&w,&h) &&
      w==1026 && h==759;
  free(decoded);decoded=NULL;
  for(int i=0;i<(progressive?10:100) && ok;++i) {
    ok=booksDecodeJpeg(encoded,length,&decoded,&w,&h) && w==1026 && h==759;
    free(decoded);decoded=NULL;
  }
  const unsigned char invalid[32]={0};
  ok=ok && !booksDecodeJpeg(invalid,sizeof(invalid),&decoded,&w,&h);
  free(decoded);
  const char* path="books-large-jpeg-probe-test.jpg";
  FILE* file=fopen(path,"wb");
  if(!file)ok=0;
  else {
    size_t written=fwrite(encoded,1,length,file);
    int closed=fclose(file);
    ok=ok && written==length && closed==0 &&
      booksProbeJpegFile(path,&w,&h) && w==2051 && h==1517;
    remove(path);
  }
  free(encoded);
  if(!ok)fprintf(stderr,"Large JPEG scaling regression: %ux%u\n",w,h);
  return ok?0:1;
}

int main(void) {return run(0) || run(1);}
