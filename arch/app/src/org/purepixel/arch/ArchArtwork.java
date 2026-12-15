package org.purepixel.arch;

import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.ColorFilter;
import android.graphics.LinearGradient;
import android.graphics.Paint;
import android.graphics.Path;
import android.graphics.Picture;
import android.graphics.PixelFormat;
import android.graphics.RadialGradient;
import android.graphics.Rect;
import android.graphics.Shader;
import android.graphics.drawable.Drawable;
import android.view.View;
import java.util.Random;

/** A static lakeside panorama. Record once per size, including during long progress operations. */
final class ArchArtwork extends Drawable {
    private final boolean night;
    private final boolean stacked;
    private final float density;
    private final Paint brush = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Path edge = new Path();
    private Picture landscape;
    private Canvas c;

    ArchArtwork(boolean night, boolean stacked, float density) {
        this.night = night;
        this.stacked = stacked;
        this.density = density;
    }

    private int tone(int day, int dark) { return night ? dark : day; }

    private Paint color(int value) {
        brush.setStyle(Paint.Style.FILL);
        brush.setShader(null);
        brush.setColor(value);
        return brush;
    }

    private Paint sky(int top, int bottom, float a, float b) {
        color(Color.WHITE).setShader(new LinearGradient(0, a, 0, b, top, bottom, Shader.TileMode.CLAMP));
        return brush;
    }

    private void polygon(Paint paint, float... p) {
        edge.rewind();
        edge.moveTo(p[0], p[1]);
        for (int i = 2; i < p.length; i += 2) edge.lineTo(p[i], p[i + 1]);
        edge.close();
        c.drawPath(edge, paint);
    }

    private void ridge(int col, float... p) { polygon(color(col), p); }

    private void bird(float x, float y, float size) {
        edge.rewind();
        edge.moveTo(x - size, y - size * .45f);
        edge.quadTo(x - size * .35f, y - size * .48f, x, y);
        edge.quadTo(x + size * .25f, y - size * .8f, x + size * .86f, y - size * .84f);
        edge.quadTo(x + size * .34f, y - size * .55f, x, y + size * .31f);
        edge.quadTo(x - size * .44f, y - size * .3f, x - size, y - size * .45f);
        c.drawPath(edge, color(tone(0xff366285, 0xffbad9f5)));
    }

    private void pine(float x, float y, float h, int col) {
        float w = h * .178f;
        c.drawRect(x - w * .065f, y - h * .3f, x + w * .065f, y, color(col));
        ridge(col, x, y-h, x+w*.36f,y-h*.66f, x+w*.19f,y-h*.71f,
                x+w*.64f,y-h*.44f, x+w*.33f,y-h*.5f, x+w*.87f,y-h*.24f,
                x+w*.55f,y-h*.3f, x+w,y-h*.08f, x,y-h*.14f, x-w,y-h*.08f,
                x-w*.56f,y-h*.31f, x-w*.89f,y-h*.25f, x-w*.35f,y-h*.51f,
                x-w*.65f,y-h*.45f, x-w*.20f,y-h*.71f, x-w*.37f,y-h*.67f);
    }

    private void pines(Random random, int col, int x0, int x1, float y0, float y1, float maxHeight) {
        for (float x=x0; x<x1; x+=Math.max(1.6f,random.nextFloat()*maxHeight*.24f)) {
            float t=(x-x0)/(x1-x0);
            pine(x, y0+(y1-y0)*t+2f, maxHeight*(.33f+random.nextFloat()*.67f), col);
        }
    }

    private void paintScene(float aspect) {
        Random random = new Random(132);
        int mist = tone(0xffe2f3ff, 0xff142d47);
        sky(tone(0xff79bbef,0xff112246),tone(0xffebfaff,0xff417caa),0,180);
        c.drawRect(0,-800,700,300,brush);
        if (night) {
            for (int i=0;i<90;i++) {
                float x=random.nextFloat()*700f, y=random.nextFloat()*115f;
                c.drawCircle(x,y,.34f+random.nextFloat()*.96f,color(0xaff2f9ff));
            }
        }
        float sunX=340, sunY=89;
        c.save();
        c.scale(aspect, 1, sunX, sunY);
        color(Color.WHITE).setShader(new RadialGradient(sunX,sunY,118,
                tone(0xcdfff8ce,0x6494defe),tone(0x00ffefb5,0x0094defe),Shader.TileMode.CLAMP));
        c.drawCircle(sunX,sunY,118,brush);
        c.drawCircle(sunX,sunY,37,color(tone(0xfffff9df,0xffe5f7ff)));
        if (night) {
            c.drawCircle(329,74,5,color(0x225094c6));
            c.drawCircle(345,101,8,color(0x20629bcc));
            c.drawCircle(350,78,3.5f,color(0x235094c6));
        }
        c.restore();
        int cloud=tone(0x92ffffff,0x344e91c0);
        ridge(cloud, 125,95,164,91,181,86,219,84,247,92,275,93,289,97);
        ridge(cloud, 266,110,301,105,321,105,345,111,367,113,214,113);
        ridge(cloud, 530,68,572,62,590,53,621,51,655,61,677,61,700,57,700,69);
        ridge(cloud, 559,76,641,75,673,78,519,79);
        if (!night) {
            bird(254,69,7); bird(269,58,5); bird(282,73,4);
        }
        int horizon=tone(0xff95cae8,0xff427ba2);
        ridge(horizon, 0,182,70,146,102,158,160,108,207,155,239,130,274,150,
                311,127,342,143,401,94,447,160,496,107,541,133,610,83,671,122,700,110,700,225,0,225);
        int snow=tone(0xfff6fcff,0xff9fcee4);
        int ice=tone(0xffcae7fa,0xff70a0c5);
        ridge(ice,539,135,610,83,640,102,625,102,618,97,606,102,600,97,597,105,593,100,578,116);
        ridge(tone(0xff5d9fce,0xff2e5b8a),0,200,153,125,189,147,215,133,241,144,266,134,305,166,
                350,147,414,162,476,148,548,136,600,105,626,120,661,99,700,120,700,218,0,218);
        // Sunlit west face, snowfields and the ridge in shadow.
        polygon(sky(tone(0xff2675b3,0xff285082),tone(0xff9fcee9,0xff558baf),45,204),
                256,205,333,152,373,122,398,99,421,90,460,37,476,59,491,77,507,80,534,108,
                552,112,586,143,654,187,700,208,700,226,256,226);
        ridge(tone(0xff4c94ca,0xff306492),263,200,350,151,395,132,418,105,451,79,410,139,382,147,358,177);
        ridge(tone(0xff185c98,0xff193b67),459,38,475,60,507,80,532,105,552,112,588,145,
                639,179,594,164,575,161,531,134,504,119,495,119,467,87,460,79,443,103,451,78);
        ridge(tone(0xff2b75af,0xff1e4775),475,90,506,105,534,125,506,117,538,150,503,133);
        ridge(tone(0xff2b77aa,0xff22517d),479,113,508,153,541,169,503,160,475,135,444,146);
        ridge(ice,380,118,398,99,421,90,460,37,477,64,489,81,461,65,449,85,431,102,435,87,
                407,118,408,104,393,117,401,102);
        ridge(snow,368,128,398,98,420,90,446,53,460,37,458,59,449,64,430,83,415,96,410,94);
        ridge(snow,460,37,477,59,490,75,506,79,531,105,510,92,497,91,478,76,485,89,473,80,463,61);
        ridge(ice,495,80,507,80,533,105,550,112,569,129,542,114,524,109,508,92);
        ridge(ice,396,130,419,105,401,131,384,142);
        ridge(snow,430,119,451,91,446,108,436,112,421,137);
        ridge(tone(0xff448ac0,0xff20416f), 385,193,447,166,466,171,505,145,532,155,
                589,113,605,124,648,79,700,112,700,213,398,213);
        ridge(tone(0xff205b96,0xff122e53),648,79,700,108,700,160,664,127,652,104,629,125);
        ridge(ice,613,117,642,83,648,79,668,93,652,90,653,101,643,94);
        ridge(tone(0xff589fcb,0xff34658c),0,172,143,125,202,137,251,153,289,158,361,188,
                446,170,509,188,552,171,588,179,700,150,700,220,0,220);
        // Tree lines on both shores and a small lake below the peaks.
        int mid=tone(0xff2374a7,0xff1a4668);
        ridge(mid,0,183,134,136,208,154,227,174,273,181,328,204,398,214,24,230);
        pines(random,mid,196,300,156,198,12);
        int far=tone(0xff276b9b,0xff183357);
        ridge(far,352,217,417,208,449,198,478,198,530,171,565,164,592,148,
                620,153,664,125,700,137,700,223);
        pines(random,far,458,583,202,156,12);
        polygon(sky(tone(0xff78c6dc,0xff366f99),tone(0xff3e95c1,0xff123457),212,300),
                0,214,700,214,700,300,0,300);
        ridge(tone(0xff9bd7e9,0xff4d85aa),225,214,498,214,451,223,372,227,430,230,360,236,261,238);
        int front=tone(0xff124f7f,0xff102845);
        ridge(front,386,217,454,201,492,199,532,174,566,175,635,133,661,135,700,120,700,221);
        pines(random,front,455,535,207,179,16);
        pines(random,front,531,622,190,148,22);
        pines(random,front,594,702,166,123,28);
        int near=tone(0xff0f3961,0xff091b34);
        ridge(near,502,227,560,208,579,210,620,190,671,164,700,167,700,234,544,234);
        pines(random,near,518,621,228,193,27);
        pines(random,near,625,708,199,161,47);
        for(int i=0;i<29;i++){
            float x=175+random.nextFloat()*382, y=217+random.nextFloat()*75;
            c.drawRoundRect(x,y,x+random.nextFloat()*46+3,y+1.1f,1,1,color(0x448cdbef));
        }
        for (int i=0;i<18;i++){
            float x=solarX(random,sunX), y=216+random.nextFloat()*53;
            c.drawRoundRect(x,y,x+random.nextFloat()*20+7,y+1.45f,1,1,color(night?0x8eb1dfff:0xbee5fafe));
        }
        ridge(near,0,200,146,181,195,204,271,236,299,238,351,252,278,253,249,249,0,245);
        pines(random,near,154,266,197,237,32);
        int bank=tone(0xff0b3151,0xff07182b);
        ridge(bank,700,215,659,228,631,237,619,248,593,251,572,262,536,269,509,279,425,293,
                373,300,700,300);
        pines(random,bank,545,609,273,253,42);
        pines(random,bank,602,664,253,228,72);
        pine(668,243,96,bank);pine(693,247,121,bank);pine(621,257,66,bank);
        ridge(bank,0,213,165,235,239,268,295,290,332,295,362,300,0,300);
        pines(random,bank,170,243,248,274,39);
        pine(238,280,57,bank);
        // Fade only the text side of the illustration.
        int transparent=mist&0x00ffffff;
        color(Color.WHITE).setShader(stacked
                ? new LinearGradient(0,0,0,91,mist,transparent,Shader.TileMode.CLAMP)
                : new LinearGradient(0,0,308,0,new int[]{mist,mist,(mist&0xffffff)|0xcf000000,transparent},
                        new float[]{0,.22f,.52f,1},Shader.TileMode.CLAMP));
        c.drawRect(-4,-800,704,302,brush);
    }

    private float solarX(Random random,float x){return x-33+random.nextFloat()*44;}

    @Override protected void onBoundsChange(Rect bounds) {
        int w=bounds.width(),h=bounds.height();
        if (w<1||h<1) return;
        Picture next=new Picture();
        c=next.beginRecording(w,h);
        c.drawColor(tone(0xffe2f3ff,0xff142d47));
        float width=stacked?w:Math.min(w*.69f,h*3.12f);
        float height=stacked?Math.min(density*158,width*.48f):Math.min(h,width*.56f);
        c.translate(w-width,h-height);
        c.scale(width/700f,height/300f);
        paintScene((height/300f)/(width/700f));
        next.endRecording();
        landscape=next;
        c=null;
    }
    @Override public void draw(Canvas canvas) {
        if(landscape==null)return;
        int save=canvas.save();
        canvas.translate(getBounds().left,getBounds().top);
        if (getLayoutDirection() == View.LAYOUT_DIRECTION_RTL && !stacked) {
            canvas.translate(getBounds().width(), 0);
            canvas.scale(-1f, 1f);
        }
        canvas.drawPicture(landscape);
        canvas.restoreToCount(save);
    }
    @Override public void setAlpha(int alpha) { }
    @Override public void setColorFilter(ColorFilter filter) { }
    @Override public int getOpacity() { return PixelFormat.OPAQUE; }
}
