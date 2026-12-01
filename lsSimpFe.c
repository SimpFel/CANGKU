#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dirent.h>     //  DIR  / opendir / readdir  / closedir        —— 目录流
#include <sys/stat.h>   //  struct stat / lstat / S_ISDIR               —— 文件元数据
#include <unistd.h>     //  getopt / optind / readlink / close          —— POSIX 系统调用
#include <pwd.h>        //  getpwuid -> struct passwd                   —— uid 转用户名
#include <grp.h>        //  getgrgid -> struct group                    —— gid 转组名
#include <time.h>       //  localtime / strftime / time_t               —— 时间格式化
#include <errno.h>      //  errno                                       —— 错误码
#define PATHBUF 4096

//方便下文定义 Options o
typedef struct
{
    int show_all;      /* -a：1 时显示隐藏项；
                             0 时在 readdir 循环里直接 continue 跳过它们 */
    int long_fmt;      /* -l：1 时走长格式分支（权限/链接数/属主/属组/大小/时间）；
                             0 时只打印文件名 */
    int recursive;     /* -R：1 时在列完本层后，对每个子目录递归调用 list_dir；
                             0 时只处理当前层 */
    int sort_time;     /* -t：1 时 qsort 的比较函数改用 st_mtime 比较（新的在前）；
                             0 时按文件名字典序 strcmp 比较 */
    int reverse;       /* -r：1 时通过把比较函数的返回值取负，从而反转顺序；
                             它作用于“最终结果”，所以和 -t 叠加时是“旧的在前” */
    int show_ino;      /* -i：1 时每个条目最前面打印 inode 号（%9lu 右对齐）；
                             它会强制走 print_long 这条“逐条输出”的路径 */
    int show_blocks;   /* -s：1 时每个条目前面打印占用块数。
                             st_blocks 的单位是 512 字节，所以代码里 /2 换成 KB */
} Options;


static const char *g_sort_dir;              //当前正在列出的那个目录的路径
static const Options *g_sort_opt;           //在 -t 模式下用它拼出 "dir/name"，再 lstat 取 st_mtime

/*main
 └─> list_dir(dir, o)                    ← main 直接调用
       ├─> opendir / readdir / closedir  ← 库函数
       ├─> join_path(...)                ← 拼路径
       ├─> qsort(names, ..., cmp_entry)  ← 排序
       │     └─> cmp_entry(a, b)         ← qsort 利用的排序函数
       │           └─> get_mtime(...)    ← 取时间
       │                 └─> join_path / lstat
       ├─> print_long(dir, name, o)      ← 输出单个文件
       │     ├─> join_path(...)
       │     ├─> lstat(...)
       │     ├─> mode_string(...)        ← 权限转字符串
       │     ├─> getpwuid / getgrgid
       │     ├─> localtime / strftime
       │     └─> readlink(...)           ← 符号链接目标
       └─> list_dir(path, o)             ← 递归时自己调用自己
*/

/*
    -l 以长格式列出，每行一个文件，显示权限、链接数、所有者、所属组、大小、修改时间、文件名。
    把 struct stat 里的 st_mode（一个打包了“文件类型 + 9 个权限位”的整数）翻译成人类可读的 10 字符权限串
*/
void mode_string(mode_t mode,char *buf)
{
    //buf[0]：文件类型字符。
    //按 日常遇到的文件类型频率排 ,方便定下来是什么文件
    //目录 > 符号链接 > 字符设备 > 块设备 > FIFO > 套接字 > 普通文件 (如果你不这样认为，那你对)
    buf[0]=S_ISDIR(mode)?'d':
           S_ISLNK(mode)?'l':
           S_ISCHR(mode)?'c':
           S_ISBLK(mode)?'b':
           S_ISFIFO(mode)?'p':
           S_ISSOCK(mode)?'s':'-';
    
    //buf[1..3]：属主(owner/user) 的 r w x。
    buf[1]=(mode&S_IRUSR)?'r':'-';
    buf[2]=(mode&S_IWUSR)?'w':'-';
    buf[3]=(mode&S_IXUSR)?'x':'-';

    //buf[4..6]：属组(group) 的 r w x，同样的套路，只是掩码换成 GRP 版。 */
    buf[4]=(mode&S_IRGRP)?'r':'-';
    buf[5]=(mode&S_IWGRP)?'w':'-';
    buf[6]=(mode&S_IXGRP)?'x':'-';

    //buf[7..9]：其他人(other) 的 r w x，掩码换成 OTH 版。 */
    buf[7]=(mode&S_IROTH)?'r':'-';
    buf[8]=(mode&S_IWOTH)?'w':'-';
    buf[9]=(mode&S_IXOTH)?'x':'-';

    //字符串结尾手动补'\0'
    buf[10]='\0';
}

/*
    把传递的文件名字和路径拼成一个完整路径，写进 out 指向的缓冲区。
*/
static int join_path(char *out,size_t outsz,const char *dir,const char *name)
{
    /*                  out   —— 输出缓冲区

                                    outsz —— out 的总字节数（含 '\0'），用于防越界 (其实就是4096啦 毕竟我写的就是4096)

                                                        dir   —— 目录部分

                                                                        name  —— 文件名部分（不需要以 / 开头）*/
    int n;

    n=snprintf(out,outsz,"%s/%s",dir,name);         //怎么拼都有面

    return (n<0 || (size_t)n >= outsz) ? -1 : 0;    //snprintf的返回值，如果爆了4096就会返回n，实际要填的长度，
                                                    //但是path里面是被截断的
}


/*
    获得时间信息函数
*/
static time_t get_mtime(const char *dir,const char *name)
{
    char path[PATHBUF];
    struct stat st;
    if(join_path(path,sizeof(path),dir,name)<0)             //依旧拼好名
        return 0;

    if(lstat(path,&st)<0)                                   //失败就拜拜
        return 0;

    return st.st_mtime;
}


/*
    排序函数
*/

static int cmp_entry(const void *a,const void *b)
{
    const char *na;
    const char *nb;
    int r;
    na=*(const char **)a;
    nb=*(const char **)b;

    if(g_sort_opt->sort_time)                   //要不要按照时间
    {
        /*
            time_t 是 C 标准库定义的一种算术类型，用来表示日历时间（calendar time）
            本质上就是从 Unix 纪元（1970-01-01 00:00:00 UTC） 到某一时刻经过的秒数。
            在我电脑好像就是long （64位Linux）
        */
        time_t ta;                              
        time_t tb;

        ta=get_mtime(g_sort_dir,na);            //读取文件时间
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

    return g_sort_opt->reverse ? -r : r;            //如果要-r
}


/*
    复杂输出函数
*/
int print_long(const char *dir,const char *name,const Options *o)
{
    char path[PATHBUF];
    struct stat st;

    if(join_path(path,sizeof(path),dir,name)<0)         //太长
    {
        fprintf(stderr,"myls: path too long: %s/%s\n",dir,name);        //fprintf,main同理
        return -1;
    }

    if(lstat(path,&st)<0)                               //没有成功取到元数据
    {
        perror(path);
        return -1;
    }

    if(o->show_ino)
        printf("%16lu ",(unsigned long)st.st_ino);       //-i 显示每个文件的 inode 号

    if(o->show_blocks)                                   //-s 显示每个文件占用的磁盘块数
        printf("%8ld ",(long)(st.st_blocks/2));          //说实话，公式是Ds告诉我的


    if(o->long_fmt)                                      //-l
    {

        char modes[11];                                  //权限串缓冲区
        struct passwd *pw;                               //getpwuid 返回的密码文件条目，用来把数字 uid 翻成用户名
        struct group *gr;                                //getgrgid 返回的组条目，用来把数字 gid 翻成组名
        char timebuf[16];                                //格式化后的时间字符串缓冲区
        struct tm *tm;                                   //localtime 返回的“分解时间”结构

        mode_string(st.st_mode,modes);
        pw=getpwuid(st.st_uid);
        gr=getgrgid(st.st_gid);
        tm=localtime(&st.st_mtime);

        if(!tm)
            strcpy(timebuf,"??? ?? ??:??");             //时间读不到，按照格式填一点东西，防止读到未定义区域
        else
            strftime(timebuf,sizeof(timebuf),"%b %e %H:%M",tm);

        printf("%s %3lu %-8s %-8s %8ld %s %s",          //格式打印时间等信息  ，太长我给拆了
                                                        //①权限 ②链接数 ③属主 ④属组 ⑤大小 ⑥时间 ⑦文件名
               modes,
               (unsigned long)st.st_nlink,
               pw?pw->pw_name:"?",
               gr?gr->gr_name:"?",
               (long)st.st_size,
               timebuf,
               name);
    }

    else                                                //非 -l：只输出名字
        printf("%s",name);

    
    if(S_ISLNK(st.st_mode))                                 //判断是否是符号链接
    {
        char target[PATHBUF];                                  //存放链接目标路径
        ssize_t n;                                          //readlink 的返回值

        n = readlink(path, target, sizeof(target)-1);       //读取链接目标

        if(n >= 0)                                          //读取成功？
        {
            target[n] = '\0';                               //手动加字符串结束符
            printf(" -> %s", target);                       //追加 " -> 目标"
        }
    }
    
    printf("\n");                                           //换行
    return 0;                                               //成功返回
}


/*
    判断是不是"."或者".."的文件
*/
static int is_dot(const char *name)
{
    return strcmp(name,".")==0||strcmp(name,"..")==0;
}


/*list_dir()        打开目录 -> 收集文件名 -> 排序 -> 逐个输出 -> 递归
 *         |                    |
 *         |                    +--> cmp_entry()   比较函数，决定排序规则
 *         |                    |       +--> get_mtime() 按时间排时取 mtime
 *         |                    |
 *         |                    +--> print_long()  输出单个条目
 *         |                            +--> join_path()   拼 dir/name
 *         |                            +--> mode_string() 权限位 -> "drwxr-xr-x"
 *         |
 *         v
 *      cleanup:           统一释放内存、关闭目录流（保证出错也不泄漏）*/


//dir —— 要列出的目录路径
//o 与main里面的那个重名，我觉得这样好读一点
void list_dir(const char *dir,const Options *o)
{
    
    DIR *dp;                            //目录流句柄，opendir 的返回值
    char **names;                       //相当于动态数组，元素类型是 char*，每个元素指向一份 strdup 出来的文件名字符串
    size_t count=0;                     //当前已经收集了多少个名字，同时也是有效的下标上界。只在成功 strdup 之后才自增。
    size_t cap=16;                      //数组当前能装多少个指针（容量，不是字节数）初始 16，满了就翻倍（16->32->64...）
    struct dirent *entry;               /*  readdir 每次返回的目录项指针。
                                                entry->d_name 是文件名，d_type 是类型提示
                                                一律用 lstat 判断，因为有些文件系统 d_type 返回 DT_UNKNOWN）。 */
    size_t i;                           

    dp=opendir(dir);                 

    if(!dp)                             //打开失败就输出原因
    {
        perror(dir);
        return;
    }

    names=malloc(cap*sizeof(char *));
    if(!names)
    {
        perror("malloc");
        closedir(dp);                   //没进入 cleanup 逻辑，所以手动 closedir，避免句柄泄漏
        return;
    }


    while((entry=readdir(dp))!=NULL)    //循环读取，readdir自动变化
    {
        char *dup;

        if(!o->show_all && entry->d_name[0]=='.')     //有没有a，以及是不是"."".."这些什么文件
            continue;

        if(count>=cap)                  //要存的比能存的多，扩容
        {
            size_t newcap;
            char **tmp;                 //防止realloc失败丢东西
            newcap=cap*2;

            tmp=realloc(names,newcap*sizeof(char *));
            if(!tmp)
            {
                perror("realloc");      //失败报错
                goto next;
            }
            names=tmp;                  //成功交接
            cap=newcap;                 //cap更新
        }


        dup=strdup(entry->d_name);      
        
            /*不用strdup
                        下一次 readdir 调用就会覆盖它。直接存指针
                        最后整个数组 会指向同一个位置，全是最后一个文件名。*/
        
        
        if(!dup)                        //内存不够
        {
            perror("strdup");
            goto next;
        }
                                        //排除万难成功存进去
        names[count++]=dup;
    }

    closedir(dp);                       //释放句柄
    dp=NULL;                            //防止下文重复closedir

    /*
        qs调用的函数 cmp_entry 不能确定排什么文件
    */
    g_sort_dir=dir;                     
    g_sort_opt=o;

    qsort(names,count,sizeof(char *),cmp_entry);


    //打印

    for(i=0;i<count;i++)
    {
        if(o->long_fmt||o->show_ino||o->show_blocks)        //-l/-i/-s 决定走什么 
            print_long(dir,names[i],o);

        else
            printf("%s\n",names[i]);                        //没有的话直接打
    }

    if(o->recursive)                                        //R
    {
        for(i=0;i<count;i++)
        {
            char path[PATHBUF];         
            struct stat st;   

            if(join_path(path,sizeof(path),dir,names[i])<0)         //放不进去，跳过
                continue;


            /*
                递归条件: 1.取元数据成功 2.是目录 3.不是 . 和 ..
            */
            if(lstat(path,&st)==0 && S_ISDIR(st.st_mode) && !is_dot(names[i]))      
                                                            //写一个函数省事，不然if太长了......虽然好像现在就很长了
            {
                printf("\n%s:\n",path);
                list_dir(path,o);
            }
        }
    }
next:                           //完结撒花
    if(dp)                      //dp不是NULL
        closedir(dp);

    for(i=0;i<count;i++)
        free(names[i]);
    free(names);
}


int main(int argc,char **argv)  //接受输入，在下面识别
{
    Options o={0};              //整一个新的结构体o，初始化为0
    int opt;                    //识别是什么字符
    int i;

    while((opt=getopt(argc,argv,"alRtris"))!=-1)    //在里面就while
    {
        switch(opt)
        {
            case 'a':           //显示所有文件，包括以 . 开头的隐藏文件(以及 . 和 ..)
                o.show_all=1;
                break;
            case 'l':           //以长格式列出，每行一个文件，显示权限、链接数、所有者、所属组、大小、修改时间、文件名
                o.long_fmt=1;
                break;
            case 'R':           //递归列出子目录内容，遇到子目录就展开继续列
                o.recursive=1;
                break;
            case 't':           //按修改时间排序，最新的在前(默认降序)
                o.sort_time=1;
                break;
            case 'r':           //反转排序顺序,单独用没意义，通常配合其他排序参数
                o.reverse=1;
                break;
            case 'i':           //显示每个文件的 inode 号(索引节点编号)
                o.show_ino=1;
                break;
            case 's':           //显示每个文件占用的磁盘块数(默认以 512 字节块或 1K 块计)不是文件字节大小
                o.show_blocks=1;
                break;
            default:            //未定义行为，利用 stderr 将错误信息输出到屏幕上面 
                fprintf(stderr,"Usage: %s [-alRtris] [dir...]\n",argv[0]);

            return 1;       //结束main，等待下一次询问

            //break跳出 switch 继续 while ;
        }
    }

    if(optind>=argc)            /*读到非"-"，内容，停下来，开始读文件，没有文件就从这里(当前目录)开始，
                                            只询问一个文件也不用列出名字
                                */            
        list_dir(".",&o);
    else
    {
        for(i=optind;i<argc;i++)
        {
            if(argc-optind>1)   //多目录列出名字
                printf("%s:\n",argv[i]);
            list_dir(argv[i],&o);
        }
    }
    return 0;
}