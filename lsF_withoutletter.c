#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>
#include <pwd.h>
#include <grp.h>
#include <time.h>
#include <errno.h>
#define PATHBUF 4096
typedef struct
{
    int show_all;
    int long_fmt;
    int recursive;
    int sort_time;
    int reverse;
    int show_ino;
    int show_blocks;
} Options;
static const char *g_sort_dir;
static const Options *g_sort_opt;
void mode_string(mode_t mode,char *buf)
{
    buf[0]=S_ISDIR(mode)?'d':
           S_ISLNK(mode)?'l':
           S_ISCHR(mode)?'c':
           S_ISBLK(mode)?'b':
           S_ISFIFO(mode)?'p':
           S_ISSOCK(mode)?'s':'-';
    buf[1]=(mode&S_IRUSR)?'r':'-';
    buf[2]=(mode&S_IWUSR)?'w':'-';
    buf[3]=(mode&S_IXUSR)?'x':'-';
    buf[4]=(mode&S_IRGRP)?'r':'-';
    buf[5]=(mode&S_IWGRP)?'w':'-';
    buf[6]=(mode&S_IXGRP)?'x':'-';
    buf[7]=(mode&S_IROTH)?'r':'-';
    buf[8]=(mode&S_IWOTH)?'w':'-';
    buf[9]=(mode&S_IXOTH)?'x':'-';
    buf[10]='\0';
}
static int join_path(char *out,size_t outsz,const char *dir,const char *name)
{
    int n;
    n=snprintf(out,outsz,"%s/%s",dir,name);
    return (n<0||(size_t)n>=outsz)?-1:0;
}
static time_t get_mtime(const char *dir,const char *name)
{
    char path[PATHBUF];
    struct stat st;
    if(join_path(path,sizeof(path),dir,name)<0)
        return 0;
    if(lstat(path,&st)<0)
        return 0;
    return st.st_mtime;
}
static int cmp_entry(const void *a,const void *b)
{
    const char *na;
    const char *nb;
    int r;
    na=*(const char **)a;
    nb=*(const char **)b;
    if(g_sort_opt->sort_time)
    {
        time_t ta;
        time_t tb;
        ta=get_mtime(g_sort_dir,na);
        tb=get_mtime(g_sort_dir,nb);
        if(ta<tb)
            r=1;
        else if(ta>tb)
            r=-1;
        else
            r=strcmp(na,nb);
    }
    else
        r=strcmp(na,nb);
    return g_sort_opt->reverse?-r:r;
}
int print_long(const char *dir,const char *name,const Options *o)
{
    char path[PATHBUF];
    struct stat st;
    if(join_path(path,sizeof(path),dir,name)<0)
    {
        fprintf(stderr,"myls: path too long: %s/%s\n",dir,name);
        return -1;
    }
    if(lstat(path,&st)<0)
    {
        perror(path);
        return -1;
    }
    if(o->show_ino)
        printf("%16lu ",(unsigned long)st.st_ino);
    if(o->show_blocks)
        printf("%8ld ",(long)(st.st_blocks/2));
    if(o->long_fmt)
    {
        char modes[11];
        struct passwd *pw;
        struct group *gr;
        char timebuf[16];
        struct tm *tm;
        mode_string(st.st_mode,modes);
        pw=getpwuid(st.st_uid);
        gr=getgrgid(st.st_gid);
        tm=localtime(&st.st_mtime);
        if(!tm)
            strcpy(timebuf,"??? ?? ??:??");
        else
            strftime(timebuf,sizeof(timebuf),"%b %e %H:%M",tm);
        printf("%s %3lu %-8s %-8s %8ld %s %s",
               modes,
               (unsigned long)st.st_nlink,
               pw?pw->pw_name:"?",
               gr?gr->gr_name:"?",
               (long)st.st_size,
               timebuf,
               name);
    }
    else
        printf("%s",name);
    if(S_ISLNK(st.st_mode))
    {
        char target[PATHBUF];
        ssize_t n;
        n=readlink(path,target,sizeof(target)-1);
        if(n>=0)
        {
            target[n]='\0';
            printf(" -> %s",target);
        }
    }
    printf("\n");
    return 0;
}
static int is_dot(const char *name)
{
    return strcmp(name,".")==0||strcmp(name,"..")==0;
}
void list_dir(const char *dir,const Options *o)
{
    DIR *dp;
    char **names;
    size_t count=0;
    size_t cap=16;
    struct dirent *entry;
    size_t i;
    dp=opendir(dir);
    if(!dp)
    {
        perror(dir);
        return;
    }
    names=malloc(cap*sizeof(char *));
    if(!names)
    {
        perror("malloc");
        closedir(dp);
        return;
    }
    while((entry=readdir(dp))!=NULL)
    {
        char *dup;
        if(!o->show_all&&entry->d_name[0]=='.')
            continue;
        if(count>=cap)
        {
            size_t newcap;
            char **tmp;
            newcap=cap*2;
            tmp=realloc(names,newcap*sizeof(char *));
            if(!tmp)
            {
                perror("realloc");
                goto next;
            }
            names=tmp;
            cap=newcap;
        }
        dup=strdup(entry->d_name);
        if(!dup)
        {
            perror("strdup");
            goto next;
        }
        names[count++]=dup;
    }
    closedir(dp);
    dp=NULL;
    g_sort_dir=dir;
    g_sort_opt=o;
    qsort(names,count,sizeof(char *),cmp_entry);
    for(i=0;i<count;i++)
    {
        if(o->long_fmt||o->show_ino||o->show_blocks)
            print_long(dir,names[i],o);
        else
            printf("%s\n",names[i]);
    }
    if(o->recursive)
    {
        for(i=0;i<count;i++)
        {
            char path[PATHBUF];
            struct stat st;
            if(join_path(path,sizeof(path),dir,names[i])<0)
                continue;
            if(lstat(path,&st)==0&&S_ISDIR(st.st_mode)&&!is_dot(names[i]))
            {
                printf("\n%s:\n",path);
                list_dir(path,o);
            }
        }
    }
next:
    if(dp)
        closedir(dp);
    for(i=0;i<count;i++)
        free(names[i]);
    free(names);
}
int main(int argc,char **argv)
{
    Options o={0};
    int opt;
    int i;
    while((opt=getopt(argc,argv,"alRtris"))!=-1)
    {
        switch(opt)
        {
            case 'a':
                o.show_all=1;
                break;
            case 'l':
                o.long_fmt=1;
                break;
            case 'R':
                o.recursive=1;
                break;
            case 't':
                o.sort_time=1;
                break;
            case 'r':
                o.reverse=1;
                break;
            case 'i':
                o.show_ino=1;
                break;
            case 's':
                o.show_blocks=1;
                break;
            default:
                fprintf(stderr,"Usage: %s [-alRtris] [dir...]\n",argv[0]);
                return 1;
        }
    }
    if(optind>=argc)
        list_dir(".",&o);
    else
    {
        for(i=optind;i<argc;i++)
        {
            if(argc-optind>1)
                printf("%s:\n",argv[i]);
            list_dir(argv[i],&o);
        }
    }
    return 0;
}