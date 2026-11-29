void send_ack(int fd,int code)
{
    char buf[64];

    sprintf(buf,"9 %d\n",code);

    write(fd,buf,strlen(buf));
}